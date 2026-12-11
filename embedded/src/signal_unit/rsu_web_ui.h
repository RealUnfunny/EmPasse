#pragma once

#include <Arduino.h>

namespace rsu
{

    inline const char kPhoneBackendHtml[] PROGMEM = R"rawliteral(
<!DOCTYPE html><html><head><meta charset='UTF-8'>
<meta name='viewport' content='width=device-width,initial-scale=1'>
<title>Green Corridor — RSU Local Backend</title><style>
*{box-sizing:border-box;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif}
body{margin:0;padding:16px;background:#111317;color:#f3f4f6}
.wrap{max-width:480px;margin:auto;display:flex;flex-direction:column;gap:12px}
.card{background:#181b20;border:1px solid #2b303a;border-radius:16px;padding:14px}
.hdr{display:flex;justify-content:space-between;align-items:center}
.badge{font-size:11px;font-family:monospace;padding:4px 8px;border-radius:999px;background:#232832;color:#38bdf8;border:1px solid #374151}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:8px;margin-top:8px}
.tile{background:#121418;border:1px solid #262b34;border-radius:12px;padding:10px}
.lbl{font-size:10px;color:#9ca3af;text-transform:uppercase;font-family:monospace}
.val{font-size:13px;font-weight:700;margin-top:3px;word-break:break-word}
button{width:100%;padding:12px;border:none;border-radius:12px;font-weight:700;font-size:13px;cursor:pointer;margin-top:8px}
button:disabled{opacity:.55;cursor:not-allowed}
.btn-red{background:#dc2626;color:#fff}.btn-grn{background:#059669;color:#fff}.btn-gry{background:#272c35;color:#e5e7eb;border:1px solid #3f4654}
input{width:100%;padding:10px;border-radius:10px;border:1px solid #374151;background:#121418;color:#fff;margin-top:6px}
.muted{font-size:11px;color:#9ca3af}
</style></head><body><div class='wrap'>
<div class='card'><div class='hdr'><div><div style='font-weight:800;font-size:15px'>GREEN CORRIDOR TMC</div>
<div class='muted'>Signal RSU Local Host Failover Console</div></div>
<span class='badge' id='modeBadge'>HOST MODE</span></div></div>
<div class='card'><div class='lbl'>Live Intersection &amp; Ambulance State</div>
<div class='grid'>
<div class='tile'><div class='lbl'>Signal Phase</div><div class='val' id='sigPhase'>--</div></div>
<div class='tile'><div class='lbl'>RF Gate (-64dBm)</div><div class='val' id='rfGate'>--</div></div>
<div class='tile'><div class='lbl'>Ambulance Loc</div><div class='val' id='ambLoc'>--</div></div>
<div class='tile'><div class='lbl'>Destination</div><div class='val' id='ambDest'>--</div></div>
</div></div>
<div class='card'><div class='lbl'>Out-of-Coverage / Stuck In Traffic Override</div>
<input id='reasonInp' placeholder='Reason (e.g. Stuck at Marathahalli Gridlock)' value='Stuck in traffic outside RF coverage'>
<button class='btn-red' onclick='setStuck(true)'>Flag Stuck &amp; Approve Signal GREEN</button>
<button class='btn-grn' onclick='setStuck(false)'>Clear Stuck &amp; Restore Normal Cycle</button>
<button class='btn-gry' onclick='toggleMode()'>Switch SERVER / HOST Mode</button>
</div>
<div class='card'><div class='hdr'><div class='lbl'>RSU Wi-Fi Network Selector</div>
<button id='scanBtn' class='btn-gry' style='width:auto;padding:5px 10px;margin:0;font-size:11px' onclick='scanWifi()'>Scan</button></div>
<div id='wifiList' style='margin-top:8px;display:flex;flex-direction:column;gap:6px'></div>
<div id='wifiJoinBox' style='display:none;margin-top:8px'>
<div id='selSsid' style='font-size:12px;font-weight:700;color:#38bdf8'></div>
<input id='wifiPwd' type='password' placeholder='Enter Wi-Fi password...'>
<button id='joinBtn' class='btn-grn' onclick='joinWifi()'>Connect &amp; Save to Flash</button>
</div>
<div id='wifiMsg' class='muted' style='margin-top:6px'></div>
</div></div>
<script>
let curMode='HOST',chosenSsid='';
async function refresh(){
try{const r=await fetch('/api/state');if(!r.ok)return;const d=await r.json();
curMode=d.broker_mode||'HOST';
document.getElementById('modeBadge').textContent=curMode+' MODE';
document.getElementById('sigPhase').textContent=d.phase;
document.getElementById('rfGate').textContent=d.inside_perimeter?'INSIDE (RPD:1)':'OUTSIDE (RPD:0)';
document.getElementById('ambLoc').textContent=d.location;
document.getElementById('ambDest').textContent=d.destination;
}catch(e){}}
async function scanWifi(){
const btn=document.getElementById('scanBtn');
const box=document.getElementById('wifiList');
const msg=document.getElementById('wifiMsg');
btn.disabled=true;btn.textContent='Scanning...';msg.textContent='';
box.innerHTML='<div class="muted">Scanning nearby 2.4 GHz networks...</div>';
try{const r=await fetch('/api/wifi/scan');if(!r.ok)throw new Error('HTTP '+r.status);
const d=await r.json();box.innerHTML='';
if(d.error){box.innerHTML='<div class="muted">Scan error ('+d.error+'). Try again.</div>';return;}
const nets=d.networks||[];
if(!nets.length){box.innerHTML='<div class="muted">No Wi-Fi networks found. Tap Scan to retry.</div>';return;}
nets.forEach(n=>{const b=document.createElement('button');b.className='btn-gry';b.style.margin='0';b.style.textAlign='left';
b.textContent=n.ssid+' ('+n.rssi+' dBm)'+(n.secure?' [SEC]':' [OPEN]');
b.onclick=()=>{chosenSsid=n.ssid;document.getElementById('selSsid').textContent='Join: '+n.ssid;document.getElementById('wifiJoinBox').style.display='block';};
box.appendChild(b);});
}catch(e){box.innerHTML='<div class="muted">Scan failed: '+e.message+'</div>';}
finally{btn.disabled=false;btn.textContent='Scan';}}
async function joinWifi(){
if(!chosenSsid)return;
const btn=document.getElementById('joinBtn');
const msg=document.getElementById('wifiMsg');
const p=document.getElementById('wifiPwd').value;
btn.disabled=true;btn.textContent='Connecting...';msg.textContent='';
try{const r=await fetch('/api/wifi/connect',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'ssid='+encodeURIComponent(chosenSsid)+'&pass='+encodeURIComponent(p)});
const d=await r.json();msg.textContent=d.message||'Done';
if(d.connected){document.getElementById('wifiJoinBox').style.display='none';}
refresh();
}catch(e){msg.textContent='Connect error: '+e.message;}
finally{btn.disabled=false;btn.textContent='Connect & Save to Flash';}}
async function setStuck(st){
const reason=encodeURIComponent(document.getElementById('reasonInp').value||'Stuck in traffic');
await fetch('/api/stuck?active='+(st?'1':'0')+'&reason='+reason);
refresh();}
async function toggleMode(){
const next=(curMode==='SERVER')?'host':'server';
await fetch('/api/cmd?c='+encodeURIComponent('mode '+next));
refresh();}
setInterval(refresh,1200);refresh();
</script></body></html>
)rawliteral";

} // namespace rsu
