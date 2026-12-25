// web_ui.h - the phone / browser page served by the ESP32 (stored in flash, no internet needed).
#pragma once
static const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Airport Clock</title>
<style>
:root{--bg:#000;--card:#10151b;--ln:#2a3440;--g:#27e35b;--c:#19d3ff;--o:#ffa63d;--t:#e8eef4;--m:#8fa0b0;--k:#222c36}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--t);font:16px system-ui,-apple-system,sans-serif}
header{display:flex;justify-content:space-between;align-items:center;padding:10px 14px;border-bottom:1px solid var(--ln)}
header b{font-size:18px}#conn{font-size:13px;color:var(--m)}
nav{display:flex;border-bottom:1px solid var(--ln)}
nav button{flex:1;padding:12px 4px;background:none;border:0;border-bottom:3px solid transparent;color:var(--m);font-size:15px}
nav button.on{color:var(--t);border-color:var(--c)}
section{display:none;padding:12px 14px;max-width:640px;margin:auto}section.on{display:block}
.card{background:var(--card);border:1px solid var(--ln);border-radius:12px;padding:12px;margin-bottom:12px}
#h1{font-size:18px;font-weight:600}#h2{color:var(--m);font-size:14px;margin-top:2px}
.clocks{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.lbl{font-size:12px;color:var(--m);display:flex;justify-content:space-between;gap:6px}
.big{font:700 clamp(26px,8.4vw,46px)/1.1 ui-monospace,Menlo,monospace;letter-spacing:-1px;margin:4px 0}
#lt{color:var(--g)}#ut{color:var(--c)}.dt{font-size:13px;color:var(--m)}
.row{display:flex;gap:8px;margin:8px 0}
input,select{width:100%;padding:12px;border-radius:10px;border:1px solid var(--ln);background:#0b0f14;color:var(--t);font-size:17px}
#q{text-transform:uppercase;letter-spacing:1px}
button.b{padding:12px 14px;border-radius:10px;border:0;color:#fff;font-size:16px;font-weight:600;background:var(--k);white-space:nowrap}
button.go{background:#0a6b2c}button.nm{background:#14307a}button.ac{background:#6b3a0a}
#list button{display:block;width:100%;text-align:left;margin:6px 0;padding:12px;background:var(--k);color:var(--t);border:1px solid var(--ln);border-radius:10px;font-size:15px}
#list b{color:var(--c)}
.msg{min-height:20px;color:var(--o);font-size:14px;margin:4px 0}
label{display:block;font-size:13px;color:var(--m);margin:10px 0 4px}
.two{display:grid;grid-template-columns:1fr 1fr;gap:10px}
h3{margin:4px 0 8px;font-size:16px}.kv{font-size:14px;color:var(--m);line-height:1.7}.kv b{color:var(--t);font-weight:500}
.net{padding:8px 10px;margin:4px 0;background:var(--k);border-radius:8px;font-size:15px}
</style></head><body>
<header><b>Airport Clock</b><span id="conn">connecting...</span></header>
<nav><button data-t="clock" class="on">Clock</button><button data-t="edit">Add / Change</button><button data-t="time">Time &amp; Wi-Fi</button></nav>

<section id="clock" class="on">
 <div class="card"><div id="h1">Type an airport code or a city</div><div id="h2"></div></div>
 <div class="clocks">
  <div class="card"><div class="lbl"><span>LOCAL</span><span id="li"></span></div><div class="big" id="lt">--:--:--</div><div class="dt" id="ld"></div></div>
  <div class="card"><div class="lbl"><span>UTC</span><span>Zulu</span></div><div class="big" id="ut">--:--:--</div><div class="dt" id="ud"></div></div>
 </div>
 <div class="row"><input id="q" autocomplete="off" autocapitalize="characters" placeholder="Code (ORD, KORD) or city name"><button class="b" id="clr">Clear</button></div>
 <div class="row"><button class="b go" style="flex:1" id="bcode">CODE</button><button class="b nm" style="flex:1" id="bname">NAME</button><button class="b go" style="flex:1" id="benter">ENTER</button></div>
 <div class="msg" id="smsg"></div><div id="list"></div>
</section>

<section id="edit">
 <div class="card"><h3>Add or change an airport</h3>
  <div class="kv">Type a code and press Load to change an existing airport, or fill in a new one. Nothing is ever deleted.</div>
  <div class="row"><input id="e_iata" placeholder="IATA code (3)" maxlength="3" style="text-transform:uppercase"><button class="b" id="eload">Load</button></div>
  <div class="two"><div><label>ICAO code (4, optional)</label><input id="e_icao" maxlength="4" style="text-transform:uppercase"></div>
  <div><label>Country (2 letters)</label><input id="e_cc" maxlength="2" style="text-transform:uppercase"></div></div>
  <label>Time zone</label><input id="e_tz" list="zl" placeholder="America/Chicago" autocomplete="off"><datalist id="zl"></datalist>
  <label>City (30 max)</label><input id="e_city" maxlength="30">
  <label>Airport name (35 max)</label><input id="e_name" maxlength="35">
  <div class="row"><button class="b go" style="flex:1" id="esave">Save and show it</button></div>
  <div class="msg" id="emsg"></div></div>
 <div class="card"><h3>Add another search name</h3>
  <div class="kv">Example: "windy city" for ORD. Typing that name will then find the airport.</div>
  <div class="two"><div><label>Search name</label><input id="a_key"></div><div><label>Airport IATA code</label><input id="a_iata" maxlength="3" style="text-transform:uppercase"></div></div>
  <div class="row"><button class="b go" style="flex:1" id="asave">Add name</button></div><div class="msg" id="amsg"></div></div>
</section>

<section id="time">
 <div class="card"><h3>Time</h3><div class="kv" id="tinfo"></div>
  <div class="row"><button class="b ac" style="flex:1" id="tset">Set the clock from this phone</button></div><div class="msg" id="tmsg"></div></div>
 <div class="card"><h3>Wi-Fi for time sync (optional)</h3>
  <div class="kv">Only needed to fetch internet time. The clock normally runs from its own battery-backed clock. After syncing the Wi-Fi is switched off again. Your phone may drop for a few seconds while it syncs.</div>
  <div class="row"><button class="b" id="scan">Scan networks</button></div><div id="nets"></div>
  <label>Network name</label><input id="w_ssid" autocomplete="off"><label>Password</label><input id="w_pass" type="password" autocomplete="off">
  <div class="row"><button class="b" style="flex:1" id="wsave">Save only</button><button class="b go" style="flex:1" id="wsync">Save and sync time</button></div><div class="msg" id="wmsg"></div></div>
 <div class="card"><h3>About this clock</h3><div class="kv" id="ainfo"></div></div>
</section>

<script>
const $=id=>document.getElementById(id);
let S={},t0=0,lastType=0,zonesLoaded=false,sendT=0;
async function api(path,body){const o=body?{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(body)}:{};const r=await fetch(path,o);return r.json();}
const p2=n=>String(n).padStart(2,'0');
const hms=ms=>{const d=new Date(ms);return p2(d.getUTCHours())+':'+p2(d.getUTCMinutes())+':'+p2(d.getUTCSeconds())};
const ymd=ms=>{const d=new Date(ms);return['Sun','Mon','Tue','Wed','Thu','Fri','Sat'][d.getUTCDay()]+'  '+d.getUTCFullYear()+'-'+p2(d.getUTCMonth()+1)+'-'+p2(d.getUTCDate())};
const offs=o=>{const a=Math.abs(o);return'UTC'+(o<0?'-':'+')+p2(Math.floor(a/3600))+':'+p2(Math.floor(a%3600/60))};
const noAccents=s=>s.normalize('NFD').replace(/[\u0300-\u036f]/g,'');
function tick(){
  if(!S.set){$('lt').textContent='--:--:--';$('ut').textContent='--:--:--';return;}
  const now=S.utcms+(performance.now()-t0),l=now+(S.have?S.off:0)*1000;
  $('ut').textContent=hms(now);$('ud').textContent=ymd(now);
  if(S.have){$('lt').textContent=hms(l);$('ld').textContent=ymd(l);}
}
function render(){
  $('conn').textContent='live \u2022 time from '+(S.src||'--');
  if(S.have){
    $('h1').textContent=S.iata+'  '+(S.icao||'----')+'  '+S.name;
    $('h2').textContent=S.city+', '+S.cc+'   '+S.tz;
    $('li').textContent=S.abbr+'  '+offs(S.off)+(S.dst?'  DST':'');
  }
  if(document.activeElement!==$('q')&&Date.now()-lastType>1500&&$('q').value!==S.input)$('q').value=S.input;
  $('smsg').textContent=S.status||'';
  const L=$('list');L.textContent='';
  if(S.showlist&&S.list){
    S.list.forEach((it,i)=>{const b=document.createElement('button');const c=document.createElement('b');c.textContent=it[0];b.appendChild(c);b.appendChild(document.createTextNode('  '+it[1]));b.onclick=()=>act('pick',{i:i});L.appendChild(b);});
    if(S.extra>0){const d=document.createElement('div');d.className='msg';d.textContent=S.extra+' more - type more letters to narrow it down';L.appendChild(d);}
  }
}
async function poll(){
  try{S=await api('/api/state');t0=performance.now();render();}catch(e){$('conn').textContent='offline - reconnect to the clock Wi-Fi';}
  setTimeout(poll,600);
}
async function act(a,extra){try{S=await api('/api/action',Object.assign({a:a},extra||{}));t0=performance.now();render();}catch(e){}}
$('q').addEventListener('input',()=>{lastType=Date.now();clearTimeout(sendT);const v=$('q').value;sendT=setTimeout(()=>api('/api/input',{text:noAccents(v)}).catch(()=>{}),200);});
$('bcode').onclick=async()=>{await flush();act('code');};$('bname').onclick=async()=>{await flush();act('name');};$('benter').onclick=async()=>{await flush();act('enter');};
$('clr').onclick=()=>{$('q').value='';act('clear');};
async function flush(){clearTimeout(sendT);try{await api('/api/input',{text:noAccents($('q').value)});}catch(e){}}
document.querySelectorAll('nav button').forEach(b=>b.onclick=()=>{
  document.querySelectorAll('nav button,section').forEach(x=>x.classList.remove('on'));b.classList.add('on');$(b.dataset.t).classList.add('on');
  if(b.dataset.t==='edit'&&!zonesLoaded)loadZones();if(b.dataset.t==='time')loadInfo();});
async function loadZones(){try{const z=await api('/api/zones');const dl=$('zl');z.forEach(n=>{const o=document.createElement('option');o.value=n;dl.appendChild(o);});zonesLoaded=true;}catch(e){}}
$('eload').onclick=async()=>{
  const c=$('e_iata').value.toUpperCase();if(c.length<3){$('emsg').textContent='Type a 3-letter code first';return;}
  const r=await api('/api/lookup?code='+encodeURIComponent(c));
  if(r.ok){$('e_icao').value=r.icao;$('e_cc').value=r.cc;$('e_tz').value=r.tz;$('e_city').value=r.city;$('e_name').value=r.name;$('emsg').textContent='Loaded - change what you need, then Save.';}
  else{['e_icao','e_cc','e_tz','e_city','e_name'].forEach(i=>$(i).value='');$('emsg').textContent='Not found - fill in the fields to add it as a new airport.';}
};
$('esave').onclick=async()=>{
  const f={iata:$('e_iata').value,icao:$('e_icao').value,cc:$('e_cc').value,tz:$('e_tz').value,city:noAccents($('e_city').value),name:noAccents($('e_name').value),select:'1'};
  try{const r=await api('/api/entry',f);$('emsg').textContent=r.msg;}catch(e){$('emsg').textContent='No answer from the clock';}
};
$('asave').onclick=async()=>{try{const r=await api('/api/alias',{key:noAccents($('a_key').value),iata:$('a_iata').value});$('amsg').textContent=r.msg;}catch(e){$('amsg').textContent='No answer from the clock';}};
const when=e=>e?new Date(e*1000).toISOString().replace('T',' ').slice(0,19)+' UTC':'never';
async function loadInfo(){
  try{const r=await api('/api/info');
   $('tinfo').innerHTML='Time source: <b>'+r.src+'</b><br>Battery clock (RTC): <b>'+(r.rtc?(r.rtcvalid?'OK':'needs setting'):'not found')+'</b>'+(r.rtc?' &nbsp; '+r.temp+' \u00b0C':'')+'<br>Last internet sync: <b>'+when(r.lastntp)+'</b><br>Last phone connection: <b>'+when(r.lastphone)+'</b>';
   $('ainfo').innerHTML='Airports: <b>'+r.airports+'</b><br>Time zone rules: <b>'+r.tzdata+'</b><br>Data built: <b>'+r.built+'</b><br>Your entries: <b>'+r.users+' airports, '+r.aliases+' names</b><br>This clock\u2019s Wi-Fi: <b>'+r.apssid+'</b><br>Software: <b>'+r.ver+'</b>';
   if(r.ssid&&!$('w_ssid').value)$('w_ssid').value=r.ssid;}catch(e){}
}
$('tset').onclick=async()=>{try{const r=await api('/api/settime',{epoch:Math.round(Date.now()/1000)});$('tmsg').textContent=r.msg;loadInfo();}catch(e){$('tmsg').textContent='No answer from the clock';}};
$('scan').onclick=async()=>{$('nets').textContent='Scanning...';try{const n=await api('/api/scan');$('nets').textContent='';n.forEach(x=>{const d=document.createElement('div');d.className='net';d.textContent=x[0]+'   ('+x[1]+' dBm)';d.onclick=()=>{$('w_ssid').value=x[0];};$('nets').appendChild(d);});if(!n.length)$('nets').textContent='No networks found';}catch(e){$('nets').textContent='Scan failed';}};
async function wifi(sync){try{const r=await api('/api/wifi',{ssid:$('w_ssid').value,pass:$('w_pass').value,sync:sync?'1':'0'});$('wmsg').textContent=r.msg;}catch(e){$('wmsg').textContent='No answer from the clock';}}
$('wsave').onclick=()=>wifi(false);$('wsync').onclick=()=>wifi(true);
setInterval(tick,200);poll();
</script></body></html>)HTML";
