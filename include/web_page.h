// web_page.h - the single page served at "/" (no external resources: the hotspot has no internet).
// Layout after the 2026-12-20 redesign: who owes whom (Tricount), things waiting for a decision,
// balance bars, "Wpisz tankowanie", and the tank history as a timeline (refuel -> the trips it pays).
#pragma once

static const char kWebPage[] = R"HTML(<!DOCTYPE html>
<html lang="pl"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>FuelSplit</title>
<style>
:root{color-scheme:dark;--bg:#1f1f1f;--s1:#2b2b2b;--ink:#f9f9f9;--mute:#a4a4a4;--line:rgba(224,224,224,.15);
--strong:rgba(224,224,224,.4);--acc:#80aadd;--pos:#7ab948;--neg:#ee8884;--wbg:#483a0f;--wink:#e2b55e;--ibg:#253e5f;
--iink:#a9c6ea;--pri:#f9f9f9;--onpri:#151515;--chip:#0f3d30;--chipink:#9fe1cb;--amber:#ba7517;--pbar:#1d9e75;--nbar:#e24b4a}
*{box-sizing:border-box}
body{margin:0;min-height:calc(100vh + 2px);font:15px/1.4 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--ink)}
main{max-width:460px;margin:0 auto;padding:16px 14px 40px}
.hd{display:flex;justify-content:space-between;align-items:baseline}.ttl{font-size:21px;font-weight:600}
.num{font-variant-numeric:tabular-nums}.mute{color:var(--mute)}.sm{font-size:12px}
.st{margin-top:8px;display:flex;flex-wrap:wrap;gap:6px;align-items:center;font-size:12px}
.chip{background:var(--chip);color:var(--chipink);padding:3px 10px;border-radius:999px}
.cd{background:var(--s1);border:.5px solid var(--line);border-radius:12px;padding:12px 14px;margin-top:12px}
.lb{font-size:12px;color:var(--mute);margin:0 0 8px}
.dot{display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:4px;vertical-align:0}
.dot.unk{border:1.5px dashed var(--mute);background:none!important}
.row{display:flex;justify-content:space-between;align-items:center;font-size:14px;padding:4px 0;gap:8px}
.box{margin-top:10px;border-radius:8px;padding:10px 12px;background:var(--wbg);color:var(--wink)}
.box.inf{background:var(--ibg);color:var(--iink)}
.box .row{padding:0;font-size:13px}.box .sm{margin-top:2px}
.btns{display:flex;gap:6px;margin-top:8px}.btns button{flex:1}
.hr{border-top:.5px solid var(--line);margin:12px 0 8px}
.bal{display:grid;grid-template-columns:76px 1fr 1fr 70px;align-items:center;row-gap:8px;font-size:12px}
.bal .l{display:flex;justify-content:flex-end;border-right:1px solid var(--strong);height:10px}
.bal .r{display:flex;height:10px}.bal .n{text-align:right}
.bal span.b{height:10px;display:block}
.pos{color:var(--pos)}.neg{color:var(--neg)}
button{font:inherit;font-size:13px;height:34px;padding:0 12px;border-radius:8px;border:.5px solid var(--strong);
background:var(--s1);color:var(--ink);cursor:pointer}
button.pri{background:var(--pri);color:var(--onpri);border:none}
button.big{width:100%;margin-top:12px;height:46px;font-size:15px;display:flex;align-items:center;justify-content:center;gap:6px}
button.ghost{border:none;background:none;height:28px;padding:0 6px;color:var(--mute)}
button.dng{color:var(--neg)}button:disabled{opacity:.45}
input,select{font:inherit;font-size:16px;height:40px;padding:0 10px;border-radius:8px;border:.5px solid var(--strong);
background:var(--s1);color:var(--ink);width:100%}
.ic{width:16px;height:16px;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round;vertical-align:-3px}
.tl{position:relative;padding-left:22px;padding-bottom:14px}
.tl:before{content:"";position:absolute;left:6px;top:14px;bottom:0;border-left:1px solid var(--strong)}
.tl:last-child{padding-bottom:0}.tl:last-child:before{display:none}
.nd{position:absolute;left:0;top:3px;width:13px;height:13px;border-radius:50%;background:var(--s1);border:2px solid var(--mute)}
.tt{display:flex;justify-content:space-between;align-items:center;font-size:14px;font-weight:600}
.sbar{display:flex;height:12px;border-radius:4px;overflow:hidden;gap:2px;margin-top:6px}
.sbar span{display:block;min-width:3px}.sbar .unk{background:repeating-linear-gradient(45deg,var(--mute) 0 2px,transparent 2px 5px)}
.dash{margin-top:6px;height:12px;border-radius:4px;border:1px dashed var(--amber)}
.leg{display:flex;flex-wrap:wrap;gap:4px 10px;margin-top:6px;font-size:12px;color:var(--mute)}
.trip{display:flex;justify-content:space-between;align-items:center;font-size:13px;padding:7px 0;border-top:.5px solid var(--line);cursor:pointer}
.trips{margin-top:8px}
.links{display:flex;justify-content:space-between;margin-top:16px;font-size:13px}
.links a{color:var(--acc);cursor:pointer;display:flex;gap:4px;align-items:center}
#bg{position:fixed;inset:0;background:rgba(0,0,0,.35);display:none}
#sh{position:fixed;left:0;right:0;bottom:0;max-height:88vh;overflow:auto;background:var(--s1);border-radius:16px 16px 0 0;
padding:8px 16px 24px;display:none;max-width:460px;margin:0 auto;overscroll-behavior:contain}
#sh h3{font-size:17px;margin:10px 0 4px}#sh p{font-size:13px;color:var(--mute);margin:4px 0 12px}
.grab{width:36px;height:5px;border-radius:3px;background:var(--strong);margin:0 auto}
.shtop{position:sticky;top:-8px;margin:-8px -16px 0;padding:10px 16px 6px;background:var(--s1);display:flex;align-items:center;touch-action:none;z-index:1}
.shtop .grab{flex:1;max-width:36px;margin:0 auto}.x{position:absolute;right:10px;top:4px;width:34px;height:34px;border:none;background:none;font-size:22px;line-height:1;color:var(--mute);padding:0}
#sh{transition:transform .2s ease-out}#sh.drag{transition:none}
.steps{margin:8px 0 0;padding-left:20px;font-size:13px;line-height:1.5}.steps li{margin:3px 0}
.fld{margin:10px 0}.fld label{display:block;font-size:12px;color:var(--mute);margin-bottom:4px}
.ck{display:flex;align-items:center;gap:8px;padding:9px 0;border-top:.5px solid var(--line);font-size:15px}
.ck input{width:20px;height:20px}
.mi{display:block;width:100%;text-align:left;height:46px;border:none;border-top:.5px solid var(--line);border-radius:0;background:none;font-size:15px}
#msg{position:fixed;left:50%;bottom:20px;transform:translateX(-50%);background:var(--pri);color:var(--onpri);padding:9px 14px;
border-radius:8px;display:none;max-width:90%;font-size:14px;z-index:9}
</style></head><body><main>
<div class="hd"><span class="ttl">FuelSplit</span><span class="num sm mute" id="odo"></span></div>
<div class="st" id="st"><span class="mute">Łączenie…</span></div>
<div id="car" class="sm mute" style="margin-top:4px"></div>
<div id="enroll"></div>
<div class="cd" id="settle"></div>
<button class="big pri" onclick="refuelSheet()"><svg class="ic" viewBox="0 0 24 24"><path d="M14 11h1a2 2 0 0 1 2 2v3a1.5 1.5 0 0 0 3 0V9l-3-3M4 20V6a2 2 0 0 1 2-2h6a2 2 0 0 1 2 2v14M3 20h12M4 11h10"/></svg>Wpisz tankowanie</button>
<div class="cd"><p class="lb">Historia baku</p><div id="tl"></div></div>
<div class="links"><a onclick="peopleSheet()"><svg class="ic" viewBox="0 0 24 24"><path d="M5 7a4 4 0 1 0 8 0a4 4 0 1 0-8 0M3 21v-2a4 4 0 0 1 4-4h4a4 4 0 0 1 4 4v2M16 3.13a4 4 0 0 1 0 7.75M21 21v-2a4 4 0 0 0-3-3.85"/></svg>Osoby i telefony</a>
<a onclick="helpSheet()"><svg class="ic" viewBox="0 0 24 24"><path d="M12 3a9 9 0 1 0 0 18a9 9 0 0 0 0-18M12 8h.01M11 12h1v4h1"/></svg>Jak to działa</a></div>
</main><div id="bg" onclick="closeSheet()"></div><div id="sh"></div><div id="msg"></div>
<script>
const PC=['#1D9E75','#7F77DD','#D85A30','#378ADD','#D4537E','#BA7517','#639922','#888780'];
let S=null,last='',busy=false;
const $=id=>document.getElementById(id);
const col=id=>PC[id%8];
const amt=c=>(c<0?'−':'')+(Math.abs(c)/100).toFixed(2).replace('.',',');
const zl=c=>amt(c)+' zł';
const Lt=ul=>(ul/1e6).toFixed(ul<1e6?2:1).replace('.',',')+' L';
const esc=s=>String(s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const per=id=>S.people.find(p=>p.id==id);
const pn=id=>{const p=per(id);return p?esc(p.name):'#'+id};
const dot=id=>'<span class="dot" style="background:'+col(id)+'"></span>';
const udot='<span class="dot unk"></span>';
const bits=m=>{let a=[];for(let i=0;i<32;i++)if(m>>>i&1)a.push(i);return a};
const active=()=>S.people.filter(p=>!p.retired);
const eff=k=>{while(k>0&&S.tanks[k]&&S.tanks[k].deleted)k--;return k};
const IC={dots:'<path d="M5 12h.01M12 12h.01M19 12h.01" stroke-width="3"/>',chev:'<path d="M9 6l6 6l-6 6"/>',
 alert:'<path d="M12 3a9 9 0 1 0 0 18a9 9 0 0 0 0-18M12 8v4M12 16h.01"/>',
 gas:'<path d="M14 11h1a2 2 0 0 1 2 2v3a1.5 1.5 0 0 0 3 0V9l-3-3M4 20V6a2 2 0 0 1 2-2h6a2 2 0 0 1 2 2v14M3 20h12M4 11h10"/>'};
const ic=n=>'<svg class="ic" viewBox="0 0 24 24">'+IC[n]+'</svg>';
function msg(t){const m=$('msg');m.textContent=t;m.style.display='block';clearTimeout(msg.t);msg.t=setTimeout(()=>m.style.display='none',3000)}
function get(url,opt){const c=new AbortController();const t=setTimeout(()=>c.abort(),8000);  // no hanging on a lost Wi-Fi
  return fetch(url,Object.assign({signal:c.signal},opt||{})).finally(()=>clearTimeout(t))}
async function post(path,data){
  busy=true;
  try{const r=await get(path,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(data)});
    const j=await r.json();if(!j.ok){msg(j.error||'Błąd');return false}await load(true);return true}
  catch(e){msg('Brak połączenia z autem – czy telefon jest w sieci FuelSplit?');return false}finally{busy=false}}
async function load(force){
  if(busy&&!force)return;
  try{const r=await get('/api/state');const t=await r.text();if(t==last&&!force)return;const s=JSON.parse(t);if(!s.ok)return;
    last=t;S=s;render()}
  catch(e){$('st').innerHTML='<span class="mute">Brak połączenia z autem – czy telefon jest w sieci FuelSplit?</span>'}}
// ---- main screen ----
function render(){
  const c=S.car;
  $('odo').textContent=c.odo>=0?c.odo.toLocaleString('pl-PL')+' km':'';
  const pres=active().filter(p=>p.present);
  $('st').innerHTML='<span class="mute">W aucie:</span>'+(pres.length?pres.map(p=>'<span class="chip">'+esc(p.name)+'</span>').join('')
    :'<span class="mute">'+(!S.scanning?'wykrywanie telefonów działa przy włączonym zapłonie':S.scanningForS<150?'szukam telefonów…':'nikt nie wykryty')+'</span>');
  const tn={0:'kluczyk wyjęty',64:'kluczyk w stacyjce',65:'radio',69:'zapłon',85:'rozruch'}[c.terminal];
  let car=[];if(c.terminal>=0)car.push(c.running?'silnik pracuje':(tn||''));if(c.tankL>=0)car.push('bak '+c.tankL+' L');if(c.rangeKm>=0)car.push('zasięg '+c.rangeKm+' km');
  if(S.live)car.push('trwa przejazd: '+Lt(S.live.ul)+', '+S.live.min+' min');
  $('car').textContent=car.filter(x=>x).join(' · ');
  const e=S.enroll;
  $('enroll').innerHTML=e.state=='waiting'?'<div class="box inf"><b>Dodawanie telefonu: '+esc(e.name)+'</b><div class="sm">W ustawieniach Bluetooth wybierz „FuelSplit” i potwierdź parowanie (zostało '+e.left+' s). <a style="text-decoration:underline;cursor:pointer" onclick="peopleSheet()">Instrukcja</a></div></div>'
    :e.state=='done'?'<div class="box inf">Dodano telefon: <b>'+esc(e.name)+'</b>.</div>'
    :e.state=='failed'?'<div class="box">Nie udało się dodać telefonu: '+esc(e.error||'')+'</div>':'';
  enrollPanel();
  renderSettle();renderTimeline();
}
function transfers(){  // fewest transfers: biggest debtor pays biggest creditor
  const d=[],c=[];S.people.forEach(p=>{if(p.balance<0)d.push({id:p.id,v:-p.balance});else if(p.balance>0)c.push({id:p.id,v:p.balance})});
  const out=[],srt=a=>a.sort((x,y)=>y.v-x.v);srt(d);srt(c);
  while(d.length&&c.length){const x=Math.min(d[0].v,c[0].v);out.push([d[0].id,c[0].id,x]);d[0].v-=x;c[0].v-=x;
    if(!d[0].v)d.shift();if(!c[0].v)c.shift();srt(d);srt(c)}
  return out}
function renderSettle(){
  let h='<p class="lb">Do rozliczenia w Tricount</p>';const tr=transfers();
  h+=tr.length?tr.map(t=>'<div class="row"><span>'+dot(t[0])+pn(t[0])+' → '+pn(t[1])+'</span><span class="num" style="font-weight:600">'+zl(t[2])+'</span></div>').join('')
    :'<div class="row mute">Wszyscy rozliczeni.</div>';
  // waiting for a decision
  for(const t of S.tanks)if(t.refuel&&!t.deleted&&t.paid&&t.unsplit)
    h+='<div class="box"><div class="row"><span>'+ic('alert')+' Czeka na podział</span><span class="num" style="font-weight:600">'+zl(t.unsplit)+'</span></div>'
      +'<div class="sm">Tankowanie #'+t.k+' · nikt nie jechał od poprzedniego</div>'
      +'<div class="btns"><button onclick="shareAll('+t.k+')">Podziel równo</button><button onclick="shareSheet('+t.k+')">Wybierz osoby</button></div></div>';
  if(S.unknownCents){const n=S.segs.filter(s=>!s.people&&s.ul&&!s.open).length;
    h+='<div class="box"><div class="row"><span>'+ic('alert')+' Czeka na przypisanie</span><span class="num" style="font-weight:600">'+zl(S.unknownCents)+'</span></div>'
      +'<div class="sm">'+n+' '+(n==1?'przejazd':'przejazdy')+' bez wykrytych osób</div><div class="btns"><button onclick="unknownSheet()">Przypisz przejazdy</button></div></div>'}
  for(const t of S.tanks)if(t.refuel&&!t.deleted&&!t.paid)
    h+='<div class="box inf"><div class="row"><span>'+ic('gas')+' Tankowanie #'+t.k+' bez kwoty</span><button onclick="paySheet('+t.k+')">Wpisz kwotę</button></div></div>';
  // balance bars
  const ps=S.people.filter(p=>p.paid||p.owed);
  if(ps.length){const mx=Math.max(1,...ps.map(p=>Math.abs(p.balance)));
    h+='<div class="hr"></div><p class="lb">Saldo'+(S.unsplitCents||S.unknownCents?' (bez kwot czekających)':'')+'</p><div class="bal">';
    for(const p of ps){const w=Math.round(Math.abs(p.balance)*100/mx);
      h+='<span>'+pn(p.id)+'</span><span class="l">'+(p.balance<0?'<span class="b" style="width:'+w+'%;background:var(--nbar);border-radius:3px 0 0 3px"></span>':'')+'</span>'
        +'<span class="r">'+(p.balance>0?'<span class="b" style="width:'+w+'%;background:var(--pbar);border-radius:0 3px 3px 0"></span>':'')+'</span>'
        +'<span class="num n '+(p.balance>0?'pos':p.balance<0?'neg':'mute')+'">'+(p.balance>0?'+':'')+amt(p.balance)+'</span>'}
    h+='</div>'}
  $('settle').innerHTML=h}
function useBar(t){  // fuel shares of a tank: bar + legend in %
  const tot=t.fuelUl;if(!tot)return'';
  return'<div class="sbar">'+t.use.map(u=>'<span style="flex:'+u.ul+';background:'+col(u.id)+'"></span>').join('')+(t.unknownUl?'<span class="unk" style="flex:'+t.unknownUl+'"></span>':'')+'</div>'
    +'<div class="leg num">'+t.use.map(u=>'<span>'+dot(u.id)+pn(u.id)+' '+Math.round(u.ul*100/tot)+'%</span>').join('')+(t.unknownUl?'<span>'+udot+'nieznani '+Math.round(t.unknownUl*100/tot)+'%</span>':'')+'</div>'}
function tripRows(k,t){
  const ss=S.segs.filter(s=>s.tank==k);if(!ss.length)return'';
  const cnt={};S.segs.forEach(s=>cnt[s.trip]=(cnt[s.trip]||0)+1);
  let h='<div class="trips">'+ss.map(s=>{
    const part=cnt[s.trip]>1?' ('+(S.segs.filter(x=>x.trip==s.trip&&x.seq<=s.seq).length)+'/'+cnt[s.trip]+')':'';
    return'<div class="trip" onclick="tripSheet('+s.seq+')"><span>Przejazd '+s.trip+part+' <span class="mute">· '+(s.km?s.km+' km · ':'')+Lt(s.ul)+(s.open?' · trwa':'')+'</span></span>'
      +'<span style="white-space:nowrap">'+(s.people?bits(s.people).map(dot).join(''):udot)+'<span class="mute">'+ic('chev')+'</span></span></div>'}).join('');
  if(t&&t.segments>ss.length)h+='<div class="sm mute" style="padding-top:6px">+ '+(t.segments-ss.length)+' starszych przejazdów</div>';
  return h+'</div>'}
function renderTimeline(){
  const cur=S.tank,ct=S.tanks[cur]||{fuelUl:0,use:[]};
  let h='<div class="tl"><span class="nd" style="border-color:var(--acc)"></span><div style="font-size:14px;font-weight:600">Teraz</div>'
    +(ct.fuelUl?'<div class="sm mute">Spalone '+Lt(ct.fuelUl)+' · rozliczy się przy następnym tankowaniu</div>'+useBar(ct)+tripRows(cur,ct)
     :'<div class="sm mute">Brak przejazdów od ostatniego tankowania</div>')+'</div>';
  for(let k=S.tanks.length-1;k>=1;k--){const t=S.tanks[k];if(!t.refuel)continue;
    if(t.deleted){h+='<div class="tl"><span class="nd"></span><div class="tt mute" style="font-weight:400"><span>Tankowanie #'+k+' usunięte</span><button onclick="unref('+k+',0)">Przywróć</button></div></div>';continue}
    const pk=eff(k-1),pt=S.tanks[pk];
    h+='<div class="tl"><span class="nd" style="border-color:'+(t.paid&&!t.unsplit?'var(--mute)':'var(--amber)')+'"></span>'
      +'<div class="tt"><span>'+ic('gas')+' Tankowanie #'+k+'</span><button class="ghost" aria-label="Więcej opcji" onclick="refuelMenu('+k+')">'+ic('dots')+'</button></div>'
      +'<div class="sm mute num">'+(t.paid?'zapłata '+zl(t.amount)+(t.by>=0?' ('+pn(t.by)+')':''):'kwota nie wpisana')
      +' · '+(t.manual?'dodane ręcznie':t.fromL+' → '+t.toL+' L')+(t.share?' · podział ręczny':'')+'</div>';
    if(t.paid&&t.unsplit)h+='<div class="dash"></div><div class="sm" style="color:var(--wink);margin-top:4px">Niepodzielone</div>';
    else if(t.paid){
      h+='<div class="sbar">'+t.split.map(x=>'<span style="flex:'+x.cents+';background:'+col(x.id)+'"></span>').join('')+(t.splitUnknown?'<span class="unk" style="flex:'+t.splitUnknown+'"></span>':'')+'</div>'
        +'<div class="leg num">'+t.split.map(x=>'<span>'+dot(x.id)+pn(x.id)+' '+amt(x.cents)+'</span>').join('')+(t.splitUnknown?'<span>'+udot+'nieznani '+amt(t.splitUnknown)+'</span>':'')+'</div>'}
    else if(pt&&pt.fuelUl)h+=useBar(pt);
    h+=tripRows(pk,pt)+'</div>'}
  $('tl').innerHTML=h}
// ---- sheets ----
function sheet(h){const e=$('sh');e.innerHTML='<div class="shtop"><div class="grab"></div><button class="x" aria-label="Zamknij" onclick="closeSheet()">×</button></div>'+h;
  e.style.transform='';e.style.display='block';e.scrollTop=0;$('bg').style.display='block';
  // Android's captive-portal window reloads the page on a pull-down whenever the page is scrolled to the top
  // (a native pull-to-refresh that JS cannot cancel); 1 px down, it treats the pull as a scroll instead.
  if(scrollY<1)scrollTo(0,1)}
function closeSheet(){$('sh').style.display='none';$('bg').style.display='none'}
// swipe down to close: from the handle anywhere, from the content when it is scrolled to the top
(()=>{const e=$('sh');let y0=null,dy=0,t0=0;
  e.addEventListener('touchstart',ev=>{if(e.scrollTop>0&&!ev.target.closest('.shtop'))return;if(/INPUT|SELECT/.test(ev.target.tagName))return;
    y0=ev.touches[0].clientY;dy=0;t0=Date.now();e.classList.add('drag')},{passive:true});
  e.addEventListener('touchmove',ev=>{if(y0==null)return;dy=ev.touches[0].clientY-y0;
    if(dy>0){e.style.transform='translateY('+dy+'px)';ev.preventDefault()}else{e.style.transform=''}},{passive:false});
  e.addEventListener('touchend',()=>{if(y0==null)return;e.classList.remove('drag');
    const fast=dy>40&&Date.now()-t0<250;if(dy>90||fast){e.style.transform='translateY(100%)';setTimeout(closeSheet,180)}else e.style.transform='';y0=null})})();
$('bg').addEventListener('touchmove',ev=>ev.preventDefault(),{passive:false});  // page stays put under a sheet
document.addEventListener('keydown',ev=>{if(ev.key=='Escape')closeSheet()});
function payerSel(sel){const ps=active();if(sel==null){const pr=ps.filter(p=>p.present);if(pr.length==1)sel=pr[0].id}
  return'<select id="by"><option value="">wybierz…</option>'+ps.map(p=>'<option value="'+p.id+'"'+(p.id==sel?' selected':'')+'>'+esc(p.name)+'</option>').join('')+'</select>'}
const amtIn=v=>'<input id="amt" inputmode="decimal" placeholder="np. 251,37" value="'+(v?(v/100).toFixed(2).replace('.',','):'')+'">';
function newestRefuel(){for(let k=S.tanks.length-1;k>=1;k--)if(S.tanks[k].refuel&&!S.tanks[k].deleted)return k;return 0}
function refuelSheet(){if(!S)return;const k=newestRefuel();if(k&&!S.tanks[k].paid)paySheet(k,true);else newRefuelSheet()}
function paySheet(k,offerNew){const t=S.tanks[k];
  sheet('<h3>Tankowanie #'+k+'</h3><p>'+(t.manual?'Dodane ręcznie':'Wykryte przez auto: '+t.fromL+' → '+t.toL+' L'+(t.odo?' przy '+t.odo.toLocaleString('pl-PL')+' km':''))+'. Kwotę podzielimy według tego, kto ile jeździł od poprzedniego tankowania.</p>'
    +'<div class="fld"><label>Kwota z paragonu (zł)</label>'+amtIn(t.paid&&t.amount)+'</div><div class="fld"><label>Kto zapłacił?</label>'+payerSel(t.paid?t.by:null)+'</div>'
    +'<div class="btns"><button class="pri" onclick="pay('+k+')">Zapisz</button></div>'
    +(offerNew?'<p style="margin-top:14px">To inne tankowanie? <a style="color:var(--acc);cursor:pointer" onclick="newRefuelSheet()">Auto go nie wykryło – dodaj nowe</a></p>':''))}
function newRefuelSheet(){
  sheet('<h3>Nowe tankowanie</h3><p>Auto nie zauważyło tankowania? Wpisz je tutaj. Kwotę podzielimy według tego, kto ile jeździł od poprzedniego tankowania.</p>'
    +(S.tripOpen?'<div class="box">Silnik pracuje – tankowanie można dodać po jego wyłączeniu.</div>':'')
    +'<div class="fld"><label>Kwota z paragonu (zł)</label>'+amtIn(0)+'</div><div class="fld"><label>Kto zapłacił?</label>'+payerSel(null)+'</div>'
    +'<div class="btns"><button class="pri" onclick="addRefuel()"'+(S.tripOpen?' disabled':'')+'>Dodaj tankowanie</button></div>')}
function refuelMenu(k){const t=S.tanks[k];
  sheet('<h3>Tankowanie #'+k+'</h3><p class="num">'+(t.paid?zl(t.amount)+(t.by>=0?' · płatność: '+pn(t.by):''):'kwota nie wpisana')+'</p>'
    +'<button class="mi" onclick="paySheet('+k+')">'+(t.paid?'Zmień kwotę lub płatnika':'Wpisz kwotę')+'</button>'
    +(t.paid?'<button class="mi" onclick="shareSheet('+k+')">Podziel równo między wybrane osoby</button>':'')
    +(t.share?'<button class="mi" onclick="share('+k+',0)">Dziel według spalonego paliwa</button>':'')
    +(t.paid?'<button class="mi" onclick="unpay('+k+')">Usuń płatność</button>':'')
    +'<button class="mi dng" onclick="unref('+k+',1)">Usuń tankowanie</button>')}
function checks(mask,list){return list.map(id=>'<label class="ck"><input type="checkbox" value="'+id+'"'+(mask>>>id&1?' checked':'')+'>'+dot(id)+pn(id)+'</label>').join('')}
function maskOf(){let m=0;$('sh').querySelectorAll('input:checked').forEach(c=>m|=1<<c.value);return m>>>0}
function shareSheet(k){const t=S.tanks[k];
  sheet('<h3>Podział tankowania #'+k+'</h3><p>Kwota '+zl(t.amount)+' zostanie podzielona równo między zaznaczone osoby.</p>'
    +checks(t.share,active().map(p=>p.id))+'<div class="btns"><button class="pri" onclick="shareChecked('+k+')">Zapisz</button></div>')}
function tripSheet(seq){const s=S.segs.find(x=>x.seq==seq);if(!s)return;
  const ids=active().map(p=>p.id);bits(s.people).forEach(i=>{if(!ids.includes(i))ids.push(i)});
  sheet('<h3>Przejazd '+s.trip+'</h3><p class="num">'+[s.km?s.km+' km':'',Lt(s.ul),s.min+' min',s.odo?'od '+s.odo.toLocaleString('pl-PL')+' km':''].filter(x=>x).join(' · ')+'</p>'
    +(s.open?'<div class="box inf">Przejazd trwa – osoby można poprawić po jego zakończeniu.</div>'
     :'<div class="lb">Kto jechał?</div>'+checks(s.people,ids)+'<div class="btns"><button class="pri" onclick="assign('+seq+')">Zapisz</button></div>'))}
function unknownSheet(){const ss=S.segs.filter(s=>!s.people&&s.ul&&!s.open);
  sheet('<h3>Przejazdy bez osób</h3><p>Nikt nie został wykryty – wybierz, kto jechał.</p>'
    +ss.map(s=>'<div class="trip" onclick="tripSheet('+s.seq+')"><span>Przejazd '+s.trip+' <span class="mute">· '+(s.km?s.km+' km · ':'')+Lt(s.ul)+'</span></span><span class="mute">'+ic('chev')+'</span></div>').join('')
    +(S.unknownTotal>ss.length?'<p>+ '+(S.unknownTotal-ss.length)+' starszych</p>':''))}
function peopleSheet(){
  sheet('<h3>Osoby i telefony</h3><p>Telefon jest wykrywany przez Bluetooth – wystarczy, że Bluetooth jest włączony.</p>'
    +active().map(p=>'<div class="row" style="border-top:.5px solid var(--line);padding:8px 0"><span>'+dot(p.id)+esc(p.name)+(p.present?' <span class="chip sm">w aucie</span>':'')+'</span><button class="dng" onclick="forget('+p.id+')">Usuń</button></div>').join('')
    +'<div id="enst" style="margin-top:16px"></div>');enKey='';enrollPanel()}
// "add a phone": the steps, a countdown while pairing; the form is hidden then, so it cannot be sent twice
let enKey='';
function enrollPanel(){const b=$('enst');if(!b||!S)return;const e=S.enroll,w=e.state=='waiting';
  const k=w?'w'+e.left+e.name:e.state+e.name;if(k==enKey)return;enKey=k;
  const nn=$('nn'),typed=nn?nn.value:'';
  const steps='<li>Otwórz <b>Ustawienia → Bluetooth</b> na tym telefonie (tę stronę zostaw otwartą).</li>'
    +'<li>Na liście dostępnych urządzeń wybierz <b>„FuelSplit”</b> (iPhone: „Inne urządzenia”).</li>'
    +'<li>Potwierdź parowanie i wróć tutaj – po kilku sekundach zobaczysz „Dodano telefon”.</li>';
  if(w){b.innerHTML='<div class="box inf"><b>Dodawanie telefonu: '+esc(e.name)+'</b><ol class="steps">'+steps+'</ol>'
    +'<div class="sm" style="margin-top:6px">Czekam na parowanie – zostało '+e.left+' s.</div></div>';return}
  b.innerHTML=(e.state=='done'?'<div class="box inf">Dodano telefon: <b>'+esc(e.name)+'</b>. Jest już wykrywany – „FuelSplit” możesz usunąć z urządzeń Bluetooth.</div>'
      :e.state=='failed'?'<div class="box">Nie udało się dodać telefonu'+(e.name?' ('+esc(e.name)+')':'')+': '+esc(e.error||'')+'. Spróbuj jeszcze raz.</div>':'')
    +'<p class="lb" style="margin-top:14px">Dodaj telefon</p>'
    +'<p>Zrób to na telefonie, który ma być wykrywany:</p>'
    +'<ol class="steps"><li>Wpisz imię i naciśnij <b>Dodaj telefon</b>.</li>'+steps+'</ol>'
    +'<div class="fld"><input id="nn" placeholder="Imię" maxlength="31"></div>'
    +'<div class="btns"><button class="pri" id="regb" onclick="register()">Dodaj telefon</button></div>';
  if(typed)$('nn').value=typed}
function helpSheet(){
  sheet('<h3>Jak to działa</h3><p>Urządzenie w aucie wykrywa telefony pasażerów (Bluetooth) i odczytuje z auta zużycie paliwa. Każdy przejazd jest przypisany do osób, które jechały – gdy jedzie kilka osób, dzielą się po równo.</p>'
    +'<p>Przy tankowaniu wpisz kwotę z paragonu i kto zapłacił. Kwota dzielona jest według paliwa spalonego od poprzedniego tankowania – kto więcej jeździł, płaci więcej.</p>'
    +'<p>„Do rozliczenia” pokazuje najmniej przelewów, które wyrównują salda – wpisz je w Tricount. Ilości paliwa z licznika auta nie są kalibrowane: liczą się tylko proporcje.</p>')}
// ---- actions ----
async function act(p,d,ok){const bs=[...document.querySelectorAll('#sh button')];bs.forEach(b=>b.disabled=true);msg('Zapisuję…');
  const r=await post(p,d);bs.forEach(b=>b.disabled=false);if(r){closeSheet();msg(ok)}}
function pay(k){act('/api/pay',{tank:k,amount:$('amt').value,by:$('by').value},'Zapisano')}
function addRefuel(){act('/api/refuel',{amount:$('amt').value,by:$('by').value},'Dodano tankowanie')}
function unpay(k){if(confirm('Usunąć płatność za tankowanie #'+k+'?'))act('/api/pay',{tank:k,amount:'0'},'Usunięto płatność')}
function unref(k,d){if(d&&!confirm('Usunąć tankowanie #'+k+'? Użyj, gdy auto wykryło tankowanie, którego nie było, albo dodano je przez pomyłkę. Paliwo z tego baku doliczy się do poprzedniego, a płatność przestanie się liczyć (można przywrócić).'))return;
  act('/api/unrefuel',{tank:k,deleted:d},d?'Usunięto tankowanie':'Przywrócono')}
function share(k,m){act('/api/share',{tank:k,people:m},'Zapisano podział')}
function shareChecked(k){const m=maskOf();if(!m){msg('Zaznacz osoby');return}share(k,m)}
function shareAll(k){share(k,active().reduce((m,p)=>m|1<<p.id,0)>>>0)}
function assign(seq){const m=maskOf();if(!m&&!confirm('Nikt nie zaznaczony – oznaczyć przejazd jako „nieznani”?'))return;act('/api/assign',{seq:seq,people:m},'Zapisano')}
async function register(){const n=$('nn').value.trim();if(!n){msg('Wpisz imię');return}
  if(S.enroll.state=='waiting'||$('regb').disabled)return;$('regb').disabled=true;$('regb').textContent='Uruchamiam…';
  const r=await post('/api/register',{name:n});if(!r){enKey='';enrollPanel()}}  // on success load() shows the steps
function forget(id){if(confirm('Usunąć '+pn(id)+'? Telefon przestanie być wykrywany; historia i salda zostają.'))act('/api/forget',{id:id},'Usunięto')}
// Every 8 s, never in the background: the radio is shared with Bluetooth, and the ESP32 asks phones
// for their names in the quiet time between two polls (a request takes up to 5 s).
load(true);setInterval(()=>{if(!document.hidden)load()},8000);
document.addEventListener('visibilitychange',()=>{if(!document.hidden)load()});
</script></body></html>)HTML";
