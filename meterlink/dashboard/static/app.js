'use strict';
const $ = id => document.getElementById(id);
const esc = value => String(value ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const number = (v, digits = 0) => v == null || !Number.isFinite(Number(v)) ? '—' : Number(v).toLocaleString('zh-CN', {maximumFractionDigits:digits, minimumFractionDigits:digits});
const date = (us, options = {}) => us == null ? '—' : new Intl.DateTimeFormat('zh-CN', {timeZone:'Asia/Shanghai',month:'2-digit',day:'2-digit',hour:'2-digit',minute:'2-digit',second:'2-digit',hour12:false,...options}).format(new Date(us / 1000));
const clockTime = us => date(us,{month:undefined,day:undefined});
const millis = us => `${date(us)}.${String(Math.floor(us / 1000) % 1000).padStart(3,'0')}`;
const duration = seconds => seconds == null ? '尚未收到' : seconds < 60 ? `${number(Math.max(0,seconds),1)} 秒前` : seconds < 3600 ? `${number(seconds/60)} 分钟前` : seconds < 86400 ? `${number(seconds/3600,1)} 小时前` : `${number(seconds/86400,1)} 天前`;
const spanText = seconds => {let n=Math.max(0,Math.floor(seconds));const h=Math.floor(n/3600),m=Math.floor(n%3600/60),s=n%60;return `${h?h+' 小时 ':''}${m?m+' 分钟 ':''}${s||(!h&&!m)?s+' 秒':''}`.trim();};
const names = {receiving:'正常接收',receive_gap:'未收到新数据',sampling_stale:'采样未更新',observer_unavailable:'云端观察器不可用'};
const state = {device:null,window:900,history:false,paused:false,inflight:false,data:null,token:sessionStorage.getItem('meterlink-view-key') || '',request:0,controller:null};
const fragment = new URLSearchParams(location.hash.slice(1));
if (fragment.has('token')) {state.token = fragment.get('token');sessionStorage.setItem('meterlink-view-key',state.token);history.replaceState(null,'',location.pathname+location.search);}
function text(id,value){$(id).textContent=value;}
function showNotice(message,error=false){$('notice').hidden=!message;$('notice').textContent=message;$('notice').classList.toggle('error',error);}
function access(message='') {text('access-error',message);if (!$('access-dialog').open) $('access-dialog').showModal();}
async function refresh(){
  if(!state.token){access();return;}
  const ticket=++state.request;
  state.inflight=true;
  if(state.controller) state.controller.abort();
  const controller=new AbortController();state.controller=controller;
  const timer=setTimeout(()=>controller.abort(),12000);
  $('refresh').disabled=true;
  try{
    const params=new URLSearchParams({window:state.window,history:state.history?'1':'0',event_filter:$('event-filter').value});
    if(state.device) params.set('device',state.device);
    const res=await fetch(`api/dashboard?${params}`,{headers:{Authorization:`Bearer ${state.token}`},signal:controller.signal,cache:'no-store'});
    if(ticket!==state.request)return;
    if(res.status===401){state.token='';sessionStorage.removeItem('meterlink-view-key');access('密钥无效，请重新输入。');return;}
    if(!res.ok)throw new Error('暂时无法读取云端记录');
    const data=await res.json();if(ticket!==state.request)return;
    state.data=data;state.device=data.selected?.device_id ?? null;render();
  }catch(error){if(ticket===state.request){showNotice('页面暂时无法连接云端，保留上次已确认的数据。稍后会自动重试。',true);$('health').dataset.state='observer_unavailable';text('health','页面连接中断');}}
  finally{clearTimeout(timer);if(ticket===state.request){state.inflight=false;$('refresh').disabled=false;}}
}
function render(){
  const data=state.data,d=data.selected;
  text('device-count',data.devices.length);
  $('server-dot').className='small-dot '+(data.observer.healthy?'good':'warn');
  $('devices').innerHTML=data.devices.map(item=>`<button class="device-button ${item.device_id===state.device?'active':''}" data-device="${esc(item.device_id)}"><span class="small-dot ${item.health==='receiving'?'good':'warn'}"></span>${esc(item.label)}<small>${esc(item.device_id.slice(3))}</small><span class="mini-state">${esc(names[item.health])}</span></button>`).join('');
  $('devices').querySelectorAll('button').forEach(b=>b.onclick=()=>{state.device=b.dataset.device;state.history=false;refresh();});
  if(!d){showNotice('云端尚未记录任何设备，等待第一批有效采样。');return;}
  text('device-name',d.label);text('device-subtitle',`${d.device_id} · ${d.kind==='sensor'?'RS485 变送器':'DL/T645 红外电表'}`);
  $('health').dataset.state=d.health;text('health',names[d.health]);
  const storage=d.storage;
  text('storage-state',!storage?'未提供':storage.stale?'状态已过期':storage.storage_fault?'存储异常':storage.pending>=storage.capacity?'缓存已满':'状态正常');
  text('storage-used',storage?`${number(storage.pending)} / ${number(storage.capacity)} 组`:'—');
  text('storage-remaining',storage?`按当前周期估算剩余 ${number(storage.remaining_seconds/3600,1)} 小时${storage.stale?'（末次状态）':''}`:'此固件尚未提供离线缓存状态');
  text('storage-note',storage?`未入库的数据保留在设备 · 已报告丢弃 ${number(storage.dropped_new)} 组 · 存储失败 ${number(storage.write_failures)} 次 · UTC 未知的历史数据已保存 ${number(storage.untimed_saved)} 组 · 状态更新于 ${date(storage.received_us)}`:'设备尚未上报缓存状态');
  $('storage-progress').max=storage?.capacity||1;$('storage-progress').value=storage?.pending||0;
  const meter=d.kind==='meter',latest=d.latest;
  const field0=meter?'energy_kwh':'register0',field1=meter?'voltage_v':'register1';
  text('value0-label',meter?'累计电量':'寄存器 0 · 原始值');text('value1-label',meter?'电压':'寄存器 1 · 原始值');
  text('value0',number(latest?.[field0],meter?2:0));text('value1',number(latest?.[field1],meter?1:0));
  text('unit0',meter?'kWh':'');text('unit1',meter?'V':'');
  text('value0-note',meter?'最近一次有效抄表记录':'单位与倍率待确认');text('value1-note',meter?'未读取的项目显示为空':'直接显示已入库寄存器');
  text('sampling-rate',number(d.sampling_hz,2));
  text('sampling-note',`${d.health==='receiving'?'近期':'末次'}样本间隔约 ${number(d.sampling_period_ms,1)} ms`);
  text('current-count',number(d.boot.unique_samples));text('current-note',`最新序号 #${number(d.boot.max_seq)} · 按序号去重`);
  for(let i=0;i<2;i++){const label=meter?(i===0?'累计电量 · kWh':'电压 · V'):`寄存器 ${i} · 原始值`;text(`chart${i}-label`,label);text(`column${i}`,meter?(i===0?'电量 / kWh':'电压 / V'):`寄存器 ${i}`);drawChart(i);}
  text('chart-description',`${state.history?'历史窗口':'实时窗口'} · 仅展示当前启动，曲线为分桶均值，浅色带为真实最小/最大范围`);
  text('chart-window',`${date(data.window.start_us)} — ${date(data.window.end_us)}`);
  text('chart-points',`${number(data.series.reduce((n,p)=>n+p.n,0))} 组采样 · ${data.series.length} 个分桶 · 空窗不连线`);
  $('history').hidden=d.health==='receiving'&&!state.history;text('history',state.history?'返回当前时间窗口':'查看末次采样窗口');
  text('current-missing',number(d.current_missing));$('current-missing').className=d.current_missing?'warn':'good';
  text('historic-missing',number(d.historical_missing));$('historic-missing').className=d.historical_missing?'warn':'';
  text('receive-age',duration(d.receive_age_seconds));text('batch-period',d.batch_interval_ms==null?'暂不足以估算':`约 ${number(d.batch_interval_ms/1000,2)} 秒 / 批`);
  text('boot-id',d.current_boot);text('total-count',`${number(d.total_received)} 组 · ${d.boot_count} 次启动`);text('latest-sample',latest?millis(latest.sampled_us):'明细已清理或暂无采样');
  const outage=d.latest_outage;
  text('outage-title',outage?.ongoing?'本次接收空窗':'最近一次接收空窗');
  text('outage-duration',outage?spanText(outage.duration_seconds):'暂无记录');
  text('outage-window',outage?`${date(outage.start_us)} 至 ${outage.ongoing?'现在':date(outage.end_us)}`:'云端尚未记录接收中断');
  text('outage-confirmation',outage?.user_confirmation?.note||(outage?'未确认原因，仅表示这段时间没有接收记录。':''));
  $('outage-confirmation').classList.toggle('confirmed',Boolean(outage?.user_confirmation));
  text('records-description',meter?'双项同一读取周期计一组；未读取项为空':'物理单位及倍率未确认。采样时间来自设备校时，不作为精确网络时延。');
  text('sample-count',`最近 ${data.samples.length} 组`);
  $('samples').innerHTML=data.samples.length?data.samples.map(r=>`<tr><td>#${number(r.seq)}</td><td>${esc(millis(r.sampled_us))}</td><td>${number(r[field0],meter?2:0)}</td><td>${number(r[field1],meter?1:0)}</td><td>${esc(millis(r.received_us))}</td></tr>`).join(''):'<tr><td colspan="5" class="table-empty">暂无保留期内的采样明细</td></tr>';
  text('gap-count',`${data.missing_ranges_total} 段记录`);
  $('gaps').innerHTML=data.missing_ranges.length?data.missing_ranges.map(r=>`<tr><td>${esc(r.boot_id)}<span class="history-label">${r.boot_id===d.current_boot?'本次启动':'历史启动'}</span></td><td>#${number(r.first_seq)} – #${number(r.last_seq)}</td><td>${number(r.count)}</td><td>${esc(new Date(r.observed_utc).toLocaleString('zh-CN',{timeZone:'Asia/Shanghai',hour12:false}))}</td></tr>`).join(''):'<tr><td colspan="4" class="table-empty">没有未补齐的序号记录</td></tr>';
  renderEvents();text('updated',`最近更新 ${date(data.server_us)}${state.paused?' · 已暂停刷新':''}`);text('clock',`${date(data.server_us)} 北京时间`);
  const notice=!data.observer.healthy?'云端观察器当前不可用，暂时无法判断设备链路。页面展示的是最后已保存记录。':d.health==='receive_gap'?`该设备已有 ${duration(d.receive_age_seconds).replace('前','')} 未收到新数据。最近记录保留在下方，可切换查看末次采样窗口。`:d.health==='sampling_stale'?'仍有消息到达，但没有推进到新鲜采样；可能正在补传旧缓存，请结合事件记录判断。':state.history?'正在查看末次采样的历史窗口，图中的数据不代表现在仍在上传。':'';
  showNotice(notice);
  $('windows').querySelectorAll('button').forEach(b=>b.classList.toggle('selected',Number(b.dataset.window)===state.window));
}
const eventLabels={device_receive_gap:['接收出现空窗','超过阈值未收到有效消息，原因待查','warn'],device_receive_resumed:['接收恢复','重新收到有效设备数据','good'],device_boot_seen:['发现新的启动标识','启动标识变化，不能单独判断复位原因',''],device_boot_current:['当前启动已更新','新启动的采样已推进到当前时间',''],sequence_gap_observed:['发现序号缺口','部分序号暂未收到，可在后续补传后补齐','warn'],sequence_gap_filled:['序号缺口已补齐','后续数据补齐了之前缺失的序号','good'],device_sampling_stale:['采样暂未推进','接收的消息未包含新鲜采样','warn'],device_sampling_current:['新鲜采样恢复','设备采样时间已继续推进','good'],collector_disconnected:['云端订阅断开','这是云端观察器事件，不代表设备断电','warn'],collector_connected:['云端订阅已连接','观察器已重新连接 MQTT','good'],collector_subscribed:['云端订阅就绪','开始持续接收设备主题','good'],collector_started:['云端观察器启动','持续抓取程序开始运行',''],observer_blind_interval:['云端存在观察盲区','观察器不可用期间的设备状态无法确认','warn'],retention_pruned:['执行数据保留清理','清理过期明细，长期缺口证据仍保留','']};
function renderEvents(){
  if(!state.data)return;const filter=$('event-filter').value;
  const items=state.data.events;
  $('events').innerHTML=items.length?items.slice(0,30).map(e=>{const [title,description,tone]=eventLabels[e.kind]||[e.kind,'已记录运行事件',''];let note=description;const detail=e.details||{};
    if(e.kind==='device_receive_resumed'&&detail.gap_started_us)note+=` · 间隔 ${spanText((e.at_us-detail.gap_started_us)/1e6)}`;
    if(e.kind==='sequence_gap_observed'&&detail.first_seq!=null)note+=` · #${detail.first_seq}–#${detail.last_seq}`;
    return `<div class="event"><i class="event-dot ${tone}"></i><div><h3>${esc(title)}</h3><p>${esc(note)}${e.boot_id?` · ${esc(e.boot_id)}`:''}</p></div><time title="${esc(date(e.at_us))}">${esc(date(e.at_us))}</time></div>`;}).join(''):'<div class="empty-state">最近记录中没有此类事件</div>';
}
function drawChart(index){
  const {series,window:w}=state.data,host=$(`chart${index}`),key=`v${index}`;
  const rows=series.filter(p=>p[key]!=null&&Number.isFinite(p[key]));
  if(!rows.length){host.innerHTML='<div class="empty-chart">这个时间窗口暂无已保存的采样</div>';text(`chart${index}-range`,'暂无数据');return;}
  const minimum=Math.min(...rows.map(p=>p[`min${index}`])),maximum=Math.max(...rows.map(p=>p[`max${index}`]));
  const pad=Math.max((maximum-minimum)*.22,maximum===minimum?Math.max(Math.abs(maximum)*.005,.5):.15),lo=minimum-pad,hi=maximum+pad;
  const W=Math.max(280,host.clientWidth||540),H=Math.max(180,host.clientHeight||208),L=42,R=12,T=18,B=28;
  const x=t=>L+(t-w.start_us)/(w.end_us-w.start_us)*(W-L-R),y=v=>T+(hi-v)/(hi-lo)*(H-T-B);
  const color=index===0?'#3474e6':'#14a394';let svg='';
  for(let i=0;i<4;i++){const v=lo+(hi-lo)*i/3,yy=y(v);svg+=`<line class="grid-line" x1="${L}" x2="${W-R}" y1="${yy}" y2="${yy}"/><text x="${L-9}" y="${yy+4}" text-anchor="end">${number(v,1)}</text>`;}
  const ticks=W<380?3:4;
  for(let i=0;i<ticks;i++){const t=w.start_us+(w.end_us-w.start_us)*i/(ticks-1);svg+=`<text x="${x(t)}" y="${H-5}" text-anchor="${i===0?'start':i===ticks-1?'end':'middle'}">${esc(clockTime(t))}</text>`;}
  const groups=[];let group=[];
  for(const p of rows){if(group.length&&p.bucket-group[group.length-1].bucket>1){groups.push(group);group=[];}group.push(p);}if(group.length)groups.push(group);
  for(const g of groups){const points=g.map(p=>`${x(p.t_us)},${y(p[key])}`).join(' ');const band=[...g.map(p=>`${x(p.t_us)},${y(p[`max${index}`])}`),...g.slice().reverse().map(p=>`${x(p.t_us)},${y(p[`min${index}`])}`)].join(' ');svg+=`<polygon points="${band}" fill="${color}" fill-opacity=".11" stroke="none"/><polyline class="plot-line" points="${points}" stroke="${color}" fill="none"/>`;if(g.length===1)svg+=`<circle cx="${x(g[0].t_us)}" cy="${y(g[0][key])}" r="2.5" fill="${color}" stroke="none"/>`;}
  host.innerHTML=`<svg viewBox="0 0 ${W} ${H}" preserveAspectRatio="none" role="img" aria-label="${esc($(`chart${index}-label`).textContent)}：${rows.length} 个真实采样分桶，时间间断不连接">${svg}</svg>`;
  text(`chart${index}-range`,`${number(minimum,1)} — ${number(maximum,1)}`);
  host.onpointermove=event=>{const r=host.getBoundingClientRect(),target=w.start_us+((event.clientX-r.left)/r.width*W-L)/(W-L-R)*(w.end_us-w.start_us);const p=rows.reduce((best,item)=>Math.abs(item.t_us-target)<Math.abs(best.t_us-target)?item:best,rows[0]);text(`readout${index}`,`${clockTime(p.t_us)} · 均值 ${number(p[key],2)} · 范围 ${number(p[`min${index}`],1)}–${number(p[`max${index}`],1)} · ${p.n} 组`);};
}
$('access-form').onsubmit=event=>{event.preventDefault();state.token=$('access-key').value.trim();sessionStorage.setItem('meterlink-view-key',state.token);$('access-dialog').close();$('access-key').value='';refresh();};
$('access-dialog').addEventListener('cancel',event=>event.preventDefault());
$('refresh').onclick=refresh;
$('pause').onclick=()=>{state.paused=!state.paused;text('pause',state.paused?'继续刷新':'暂停刷新');if(!state.paused)refresh();else if(state.data)render();};
$('history').onclick=()=>{state.history=!state.history;refresh();};
$('windows').querySelectorAll('button').forEach(b=>b.onclick=()=>{state.window=Number(b.dataset.window);refresh();});
$('event-filter').onchange=refresh;
$('export').onclick=()=>{if(!state.data?.series.length){showNotice('当前窗口没有可导出的图表数据。');return;}const d=state.data,lines=[['device_id','boot_id','sampled_beijing','sampled_utc_us','sample_count','value0_mean','value0_min','value0_max','value1_mean','value1_min','value1_max'],...d.series.map(p=>[state.device,d.selected.current_boot,millis(p.t_us),p.t_us,p.n,p.v0,p.min0,p.max0,p.v1,p.min1,p.max1])];const blob=new Blob(['\ufeff'+lines.map(r=>r.join(',')).join('\r\n')],{type:'text/csv;charset=utf-8'}),url=URL.createObjectURL(blob),a=document.createElement('a');a.href=url;a.download=`meterlink-${state.device}-${d.selected.current_boot}.csv`;a.click();setTimeout(()=>URL.revokeObjectURL(url),1000);};
setInterval(()=>{if(!state.inflight&&!state.paused&&!document.hidden&&!$('access-dialog').open)refresh();},5000);
document.addEventListener('visibilitychange',()=>{if(!document.hidden&&!state.paused)refresh();});
refresh();
