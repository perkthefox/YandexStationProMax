"use strict";
// This layer handles navigation and presentation only. Existing controls retain
// their form state, permissions, model bindings and station command handlers.
window.stationUi = (() => {
  const $ = id => document.getElementById(id);
  // Group existing controls rather than duplicating forms or serializing their state.
  // On wide screens the default combines the groups. On phones each starts with
  // one task. Settings search can reveal a hidden group without changing the level.
  const groups = {
    music: [
      ["Плеер",":scope > :not(#musicYandexGrid), #musicMain"],
      ["Таймеры и будильники","#musicYandexGrid > .stack:not(#musicMain)"]
    ],
    remote: [
      ["Пульт",":scope > .grid-2 > .card"],
      ["Текст и приложения",":scope > .grid-2 > .stack"]
    ],
    alice: [
      ["Диалог",".settings-chat > .card:not(#assistantRoute)"],
      ["Голос",":scope > .grid-2 > .card"],
      ["Модель","#assistantRoute"]
    ],
    sound: [
      ["Звук",":scope > .grid-2 > .card"],
      ["Кольцо",":scope > .grid-2 > .stack > .card:first-child"],
      ["Экран",":scope > .grid-2 > .stack > .card:not(:first-child)"]
    ],
    home: [
      ["Яндекс","#yaHome"],
      ["Правила","#homeStudio > .house-block:first-child,#homeStudio > .house-columns"],
      ["Zigbee","#houseDevices,#homeStudio > .settings-fold,#houseXiaomi"],
      ["Сервисы","#haLocalCard,#haSetupCard,#haMain"]
    ],
    system: [
      ["Состояние","#healthCard"],
      ["Сеть",":scope > .grid-2 > .stack:nth-child(2)"],
      ["Сервис","#otaCard,#resetCard"],
      ["Дом","#yandexIotCard"]
    ]
  };
  let section = null;
  let choose = null;
  const dateFormat = new Intl.DateTimeFormat("ru-RU",{weekday:"long",day:"numeric",month:"long", timeZone:"UTC"});
  const weatherIcon = {
    cloud:'<path d="M7.5 18.5h10a4 4 0 0 0 .4-8A6 6 0 0 0 6 10a4.3 4.3 0 0 0 1.5 8.5Z"/>',
    sun:'<circle cx="12" cy="12" r="4.3"/><path d="M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1.5 1.5m11 11L19 19M5 19l1.5-1.5m11-11L19 5"/>',
    rain:'<path d="M6 15a4 4 0 0 1 0-8A6 6 0 0 1 17.5 8a3.5 3.5 0 0 1 0 7M10 14l-2 5m6-5-3 7m6-5-1 3"/>',
    snow:'<path d="M12 2v20M3.3 7l17.4 10M3.3 17 20.7 7M9 4l3 3 3-3M9 20l3-3 3 3M4 10l4-.5L7 5m10 14-1-4.5 4-.5m0-4-4-.5L17 5M7 19l1-4.5-4-.5"/>'
  };
  const setText = (node,value) => {if(node.textContent!==value)node.textContent=value;};
  let iconType="";
  // Factory alarms are a separate read-only projection. Neither a refresh nor
  // a local edit imports them into OpenStation's alarm editor.
  let fetchSchedule;
  const monthFormat = new Intl.DateTimeFormat("ru-RU",{day:"numeric",month:"long",year:"numeric",timeZone:"UTC"});
  function alarmDate(alarm) {
    const labels=[];
    if(Array.isArray(alarm.dates)) {
      for(const date of alarm.dates) {
        if(typeof date!=="string"||!/^\d{4}-\d{2}-\d{2}$/.test(date))continue;
        const day=new Date(date+"T00:00:00Z");
        if(Number.isFinite(day.getTime()))labels.push(monthFormat.format(day));
      }
    }
    if(Array.isArray(alarm.weekdaysMon1)) {
      const days=["Пн","Вт","Ср","Чт","Пт","Сб","Вс"].filter((_,i)=>alarm.weekdaysMon1.includes(i+1));
      if(days.length)labels.push(days.length===7?"Каждый день":days.join(", "));
    }
    if(alarm.timezone)labels.push(alarm.timezone==="Europe/Moscow"?"МСК":String(alarm.timezone));
    return labels.join(" · ");
  }
  function alarmList(api) {
    const refresh=$("refreshYandexAlarms");
    const box=$("yandexAlarmRows");
    const hint=$("yandexAlarmHint");
    if(!refresh||!box||!hint)return;
    const element=(tag,text)=>{
      const node=document.createElement(tag);
      node.textContent=text;
      return node;
    };
    let pending=false,next=0,last=null;
    fetchSchedule=async(force=false)=>{
      if(pending||document.hidden||!box.getClientRects().length||(!force&&Date.now()<next))return;
      pending=true;
      refresh.disabled=true;
      box.setAttribute("aria-busy","true");
      try {
        const data=await api("/api/alarms");
        if(data.yandexScheduleAvailable!==true||!Array.isArray(data.yandexAlarms))throw new Error();
        const alarms=data.yandexAlarms;
        const signature=JSON.stringify(alarms);
        if(signature===last)return;
        const enabled=document.createDocumentFragment(),inactive=document.createElement("details");
        let off=0;
        for(const alarm of alarms) {
          if(!alarm || typeof alarm.time!=="string" || typeof alarm.enabled!=="boolean")throw new Error();
          const item=document.createElement("div");
          item.className="station-alarm";
          item.append(element("time",alarm.time),element("span",alarmDate(alarm)));
          if(alarm.enabled)enabled.append(item);
          else {off++;inactive.append(item);}
        }
        if(off) {
          inactive.prepend(element("summary","Отключённые · "+off));
          enabled.append(inactive);
        }
        box.replaceChildren(enabled);
        hint.textContent=(alarms.length===off?"Нет включённых будильников. ":"")+"Управляйте будильниками Яндекса голосом на колонке.";
        last=signature;
      } catch {
        last=null;
        box.replaceChildren();
        hint.textContent="Не удалось получить расписание Яндекса. Проверьте подключение станции и обновите список.";
      } finally {
        next=Date.now()+30000;
        pending=false;
        refresh.disabled=false;
        box.removeAttribute("aria-busy");
      }
    };
    refresh.addEventListener("click",()=>fetchSchedule(true));
    document.addEventListener("visibilitychange",()=>{if(!document.hidden)fetchSchedule();});
  }

  function sync(d,time,epoch,offset) {
    $("yandexAlarmCard").hidden=d.platform==="midi"||d.hasAndroid===false;
    if(document.body.classList.contains("tab-music"))fetchSchedule?.();
    if (!$("stationTime")) return;
    if (Number.isFinite(d.time?.epochMs)) {
      setText($("stationTime"),time);
      const zone=Number.isFinite(offset)?offset:-new Date(epoch).getTimezoneOffset()*60;
      const date=dateFormat.format(new Date(epoch+zone*1000));
      setText($("stationDate"),date[0].toUpperCase()+date.slice(1));
    }
    const w=d.lastWeather;
    const valid=w && Number.isFinite(w.tempNum) && (!w.updatedEpoch || Math.abs(Date.now()/1000-w.updatedEpoch)<7200);
    $("stationSky").hidden=!valid;
    if (valid) {
      const code=String(w.conditionCode||"");
      const type=/snow|sleet/i.test(code)?"snow":/rain|shower|storm|drizzle/i.test(code)?"rain":/^(clear|sunny)$/i.test(code)?"sun":"cloud";
      if(iconType!==type){
        iconType=type;
        $("skyIcon").innerHTML='<svg aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">'+weatherIcon[type]+'</svg>';
      }
      setText($("stationTemp"),String(Math.round(w.tempNum)).replace("-","−")+"°");
      setText($("stationPlace"),[w.city,w.condition].filter(Boolean).join(" · "));
    }
  }

  function tab(name) {
    const nav=$("stationJumps");
    if (!nav) return;
    nav.replaceChildren();
    nav.hidden=true;
    section=$("tab-"+name);
    choose=null;
    if (!section || !groups[name]) {
      window.stationUi?.viewChanged?.(name,0);
      return;
    }
    const entries=groups[name].map(([label,selector])=>({label, nodes:[...section.querySelectorAll(selector)]}));
    if (entries.some(item=>!item.nodes.length))return;
    const stacks=[...section.querySelectorAll(":scope > .grid-2 > .stack")];
    const list=[{label:"Все",nodes:[]}, ...entries];
    nav.hidden=false;
    choose=index=>{
      section.classList.toggle("station-focus",index!==0&&name!=="home");
      list.forEach(({button,nodes},i)=>{
        button.setAttribute("aria-pressed",String(index===i));
        nodes.forEach(n=>n.toggleAttribute("data-topic-off",!!index&&index!==i));
      });
      for(const stack of stacks){
        stack.toggleAttribute("data-stack-off",!!index&&[...stack.children].every(child=>child.hasAttribute("data-topic-off")));
      }
      window.stationUi?.viewChanged?.(name,index);
      if(name==="music" && index!==1)fetchSchedule?.(true);
      if(name==="alice" && index===3){
        const model=$("assistantRoute").querySelector("details.settings-fold");
        if(model)model.open=true;
      }
    };
    list.forEach((entry,index)=>{
      const b=entry.button=document.createElement("button");
      b.type="button";
      b.textContent=entry.label;
      if(name==="home" && index===0) b.hidden=true;
      if(document.body.classList.contains("platform-midi") &&
         ((name==="home" && index===1)||(name==="system" && index===4))) b.hidden=true;
      b.addEventListener("click",()=>choose(index));
      nav.append(b);
    });
    if(name==="home")choose(document.body.classList.contains("platform-midi")?2:1);
    else choose(matchMedia("(max-width: 760px)").matches?1:0);
  }
  function reveal(target) {
    if(!target||!section?.contains(target)||!choose)return;
    const block=target.closest("[data-topic-off]");
    if(!block)return;
    const index=groups[section.id.slice(4)].findIndex(([,selector])=>[...section.querySelectorAll(selector)].includes(block));
    choose(index+1);
  }
  window.addEventListener("DOMContentLoaded",()=>{
    const current=document.querySelector('section.panel.active');
    if(current)tab(current.id.slice(4));
    if(!/Mac|iPad|iPhone/.test(navigator.platform))$("findSettings").querySelector("kbd").textContent="Ctrl K";
    document.addEventListener("keydown",event=>{
      if(event.defaultPrevented||event.isComposing||document.querySelector("dialog[open]"))return;
      if((event.metaKey||event.ctrlKey)&&event.code==="KeyK"){
        event.preventDefault();
        $("findSettings").click();
      }
    });
  });
  return {sync,tab,reveal,alarmList};
})();
