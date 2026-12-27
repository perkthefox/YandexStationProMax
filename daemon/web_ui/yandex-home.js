"use strict";
// The daemon owns credentials and talks to the cloud. This view only consumes
// its normalized, token-free snapshots. Missing readings are never zeroes.
const YandexHouse = (() => {
  const arr = x => Array.isArray(x) ? x : [];
  const text = x => typeof x === "string" ? x.trim() : "";
  const number = x => typeof x === "number" && Number.isFinite(x);
  const decimal = new Intl.NumberFormat("ru-RU", {maximumFractionDigits: 3});
  const pref = "devices.capabilities.";
  const features = d => arr(d.capabilities).filter(x=>x && text(x.type));
  const feature = (d, type, instance) => features(d).find(c=>c.type===pref+type && c.instance===instance);
  const online = d => d.state !== "offline";
  const power = d => {
    if(!online(d) || d.hasOn === false)return null;
    const value=typeof d.on==="boolean"?d.on:feature(d,"on_off","on")?.value;
    return typeof value==="boolean"?value:null;
  };
  const hasPower = d => d.supportsOnOff===true || !!feature(d,"on_off","on");
  const isLight = d => /^devices\.types\.light(?:\.|$)/.test(text(d.type));
  const isSensor = d => /^devices\.types\.(sensor|smart_meter)(?:\.|$)/.test(text(d.type));
  const confirmed = (item,action) => {
    if (item.group || item.scenario || !isLight(item) || !online(item)) return true;
    if (action.type === pref+"on_off") return power(item)===null;
    return action.type!==pref+"range" || action.instance!=="brightness";
  };
  const command = (d,c,v) => ({
    [d.group?"groupId":"deviceId"]:d.id, type:c.type, instance:c.instance, value:v
  });
  const units = {
    celsius:"°C",kelvin:"K",fahrenheit:"°F",percent:"%",lux:"лк",ppm:"ppm",
    volt:"В",ampere:"А",watt:"Вт",kilowatt:"кВт",kilowatt_hour:"кВт·ч",
    cubic_meter:"м³",liter:"л",mmhg:"мм рт. ст.",pascal:"Па",bar:"бар",
    microgram_per_cubic_meter:"мкг/м³",decibel:"дБ",meter_per_second:"м/с",
    parts_per_million:"ppm",hectopascal:"гПа",seconds:"с",minutes:"мин"
  };
  const labels = {
    temperature:"Температура",humidity:"Влажность",illumination:"Освещённость",co2_level:"Уровень CO₂",
    pressure:"Давление",battery_level:"Заряд",power:"Мощность",voltage:"Напряжение",amperage:"Сила тока",
    electricity_meter:"Энергия",gas_meter:"Расход газа",water_meter:"Расход воды",
    pm1_density:"Частицы PM1",pm2_5_density:"Частицы PM2.5",pm10_density:"Частицы PM10",
    tvoc:"Летучие вещества",noise_level:"Уровень шума",food_level:"Корм",water_level:"Уровень воды",
    motion:"Движение",open:"Контакт",smoke:"Дым",gas:"Газ",water_leak:"Протечка",button:"Кнопка",
    vibration:"Вибрация",fan_speed:"Скорость",thermostat:"Режим",work_speed:"Скорость работы",
    program:"Программа",swing:"Направление",cleanup_mode:"Режим уборки",backlight:"Подсветка",
    mute:"Без звука",pause:"Пауза",ionization:"Ионизация",child_lock:"Защита от детей",
    oscillation:"Поворот",keep_warm:"Подогрев",controls_locked:"Блокировка",volume:"Громкость",
    brightness:"Яркость",temperature_k:"Цветовая температура",rgb:"Цвет",scene:"Световой сценарий",
    input_source:"Источник",channel:"Канал",curtain:"Открытие",float:"Показание"
  };
  const modes = {
    auto:"Авто",heat:"Обогрев",cool:"Охлаждение",dry:"Осушение",fan_only:"Вентиляция",
    eco:"Эко",quiet:"Тихий",low:"Низкая",medium:"Средняя",high:"Высокая",turbo:"Турбо",
    min:"Минимум",max:"Максимум",normal:"Обычный",sleep:"Сон",off:"Выключено",on:"Включено",
    horizontal:"Горизонтально",vertical:"Вертикально",both:"В обе стороны",
    one:"1",two:"2",three:"3",four:"4",five:"5",six:"6",seven:"7",eight:"8",nine:"9",ten:"10"
  };
  const eventValues = {
    detected:"Обнаружено", not_detected:"Нет",opened:"Открыто",closed:"Закрыто",
    leak:"Протечка",dry:"Сухо",low:"Низкий",normal:"Норма",high:"Высокий",
    click:"Нажатие",double_click:"Двойное",long_press:"Удержание",tilt:"Наклон",fall:"Падение"
  };
  const name = key => Object.prototype.hasOwnProperty.call(labels,key)?labels[key]:text(key).replace(/_/g," ");
  const modeName = v => Object.prototype.hasOwnProperty.call(modes,v)?modes[v]:text(v).replace(/_/g," ");
  function unit(c) {
    const raw=text(c.unit).toLowerCase().split(".").pop();
    if (raw) return Object.prototype.hasOwnProperty.call(units,raw)?units[raw]:raw;
    if (["humidity","brightness","battery_level","volume"].includes(c.instance)) return "%";
    if (c.instance==="temperature") return "°C";
    return c.instance==="temperature_k"?"K":"";
  }
  function display(c,value=c.value) {
    if (number(value))return decimal.format(value)+(unit(c)?" "+unit(c):"");
    if (typeof value==="boolean")return value?"Включено":"Выключено";
    if (!text(value))return "Нет данных";
    if (c.type===pref+"mode")return modeName(value);
    return Object.prototype.hasOwnProperty.call(eventValues,value)?eventValues[value]:text(value);
  }
  function range(d,key) {
    const temp=key==="temperature";
    const c=feature(d,"range",key) || (d[temp?"supportsTemp":"supportsBrightness"]===true?
      {type:pref+"range",instance:key}:null);
    if(!c)return null;
    const min=c.min??(temp?d.tempMin:1);
    const max=c.max??(temp?d.tempMax:100);
    const step=c.precision??1;
    const value=c.value??d[temp?"targetTemp":"brightness"];
    return {...c,min,max,step,value:number(value)?value:null,
      adjustable:c.randomAccess!==false&&!c.readOnly&&!d.readOnly&&number(min)&&number(max)&&min<max&&number(step)&&step>0&&step<=max-min};
  }
  const readings = d=>arr(d.properties).filter(p=>p&&text(p.instance));
  function status(d) {
    if (!online(d)) return "Нет связи";
    if (hasPower(d)) return power(d)===null?"Нет данных":power(d)?"Включено":"Выключено";
    if (isSensor(d)||readings(d).length) {
      return readings(d).some(p=>number(p.value)||text(p.value)||typeof p.value==="boolean")?"Есть данные":"Нет данных";
    }
    return d.state==="online"?"В сети":"Нет данных";
  }
  const plural=(n,one,two,many)=>n+" "+(n%100>=11&&n%100<=14?many:n%10===1?one:n%10>=2&&n%10<=4?two:many);
  function authUrl(raw) {
    const id=text(raw);
    // Only the public application ID may enter this URL. A complete pasted
    // OAuth link or an access token is never copied into the browser location.
    if(!/^[a-zA-Z0-9]{32}$/.test(id))return "";
    return "https://oauth.yandex.ru/authorize?response_type=token&client_id="+id+
      "&redirect_uri=https%3A%2F%2Foauth.yandex.ru%2Fverification_code";
  }
  function message(r,kind="read") {
    if (r?.partial === true) return "Выполнена только часть команды. Проверьте состояние устройств.";
    if (r?.status===401 || r?.status===403) return "Яндекс не подтвердил доступ. Проверьте токен и права приложения.";
    if (r?.status===429) return "Слишком много запросов. Повторите через минуту.";
    if (kind==="write") return "Станция не подтвердила команду. Проверьте состояние перед повтором.";
    if (kind==="config") return "Подключение не подтверждено. Проверьте доступ к Яндексу и настройки приложения.";
    return "Не удалось обновить дом. Проверьте связь со станцией и повторите запрос.";
  }
  return {arr,text,number,pref,features,feature,online,power,hasPower,isLight,isSensor,confirmed,command,
          name,modeName,display,range,readings,status,plural,authUrl,message};
})();

window.createYandexHouse = ({api,showToast,openSettings,openHome}) => {
  const H=YandexHouse, $=id=>document.getElementById(id);
  const el=(tag,cls,label)=>{
    const node=document.createElement(tag);
    if (cls)node.className=cls;
    if (label!=null)node.textContent=label;
    return node;
  };
  const button=(label,cls,fn)=>{
    const node=el("button",cls,label);
    node.type="button";
    node.addEventListener("click",fn);
    return node;
  };
  const paths={
    refresh:"M20 5v6h-6M4 19v-6h6M20 11a8 8 0 0 0-14-4M4 13a8 8 0 0 0 14 4",
    settings:"M3 7h3m5 0h10M3 17h10m5 0h3M11 7a2.5 2.5 0 1 1-5 0 2.5 2.5 0 1 1 5 0Zm7 10a2.5 2.5 0 1 1-5 0 2.5 2.5 0 1 1 5 0Z",
    light:"M9 17c0-3-4-4-4-8a7 7 0 0 1 14 0c0 4-4 5-4 8ZM10 21h4M12 17v-6m-2-2 2 2 2-2",
    climate:"M12 2v20M3.3 7l17.4 10M3.3 17 20.7 7M9 4l3 3 3-3M9 20l3-3 3 3M4 10l4-.5L7 5m10 14-1-4.5 4-.5m0-4-4-.5L17 5M7 19l1-4.5-4-.5",
    thermometer:"M9 13V5a3 3 0 0 1 6 0v8a5 5 0 1 1-6 0ZM12 10v7m5-12h3m-3 4h2",
    sensor:"M12 12a.8.8 0 1 1 0 .1M8 8a6 6 0 0 0 0 8m8-8a6 6 0 0 1 0 8M5 5a10 10 0 0 0 0 14M19 5a10 10 0 0 1 0 14",
    plug:"M8 3v5m8-5v5M5 8h14v4a7 7 0 0 1-14 0ZM12 19v3",
    lock:"M7 10V7a5 5 0 0 1 10 0v3M5 10h14v11H5ZM12 15v2",
    speaker:"M7 2h10q2 0 2 2v16q0 2-2 2H7q-2 0-2-2V4q0-2 2-2ZM12 6v.2M12 11a3.5 3.5 0 1 1-.1 0Z",
    tv:"M4 4h16q2 0 2 2v10q0 2-2 2H4q-2 0-2-2V6q0-2 2-2ZM8 21h8",
    switch:"M8 2h8q4 0 4 4v12q0 4-4 4H8q-4 0-4-4V6q0-4 4-4ZM10 7h4",
    curtain:"M3 3h18M5 3v17h4V3m6 0v17h4V3M5 14h4m6 0h4",
    scenario:"m13 2-9 12h7l-1 8 10-13h-8Z",
    group:"m12 3 9 5-9 5-9-5ZM3 12l9 5 9-5M3 16l9 5 9-5",
    chevron:"m9 6 6 6-6 6",play:"M7 4v16l13-8Z",
    other:"M5 4h14q2 0 2 2v12q0 2-2 2H5q-2 0-2-2V6q0-2 2-2ZM12 8v4m-3-2a4 4 0 1 0 6 0"
  };
  function icon(type) {
    const svg=document.createElementNS("http://www.w3.org/2000/svg","svg");
    svg.setAttribute("viewBox","0 0 24 24");
    svg.setAttribute("aria-hidden","true");
    const path=document.createElementNS(svg.namespaceURI,"path");
    path.setAttribute("d",paths[type]||paths.other);
    svg.append(path);
    return svg;
  }
  $("btnYiotRefresh").append(icon("refresh"));
  $("yhSettings").append(icon("settings"));
  let snapshot=null, room="", section="devices", connected=false, configured=false, enabled=false;
  let nativeEnabled=true, source="none";
  let visible=false, settingsVisible=false, loading=false, changing=false, stale=false, next=0;
  let timer=0, generation=0, confirmAction=null;
  const dialog=$("yhDialog"), confirmBox=$("yhConfirm");
  const footer=$("yhUpdated"), alert=$("yhStatus");
  const profiles=[["devices","Устройства"],["groups","Группы"],["scenarios","Сценарии"]];
  const isHere=()=>visible&&document.visibilityState==="visible"&&
    document.body.classList.contains("tab-home")&&$("yaHome").getClientRects().length>0;
  function showMessage(label,error=false) {
    alert.hidden=!label;
    alert.textContent=label||"";
    alert.classList.toggle("yh-problem",error);
  }
  function showConfigMessage(text,error=false) {
    $("yiotStatusMsg").textContent=text;
    $("yiotStatusMsg").classList.toggle("yh-problem",error);
  }
  function resetSecrets() {
    $("yiotToken").value="";
    $("yhClient").value="";
    $("yhClientHint").textContent="";
    $("yhAuthorize").removeAttribute("href");
    $("yhAuthorize").setAttribute("aria-disabled","true");
    $("btnYiotSave").disabled=true;
  }
  function configure(cfg) {
    if(!cfg)return;
    if(typeof cfg.tokenSet==="boolean") configured=cfg.tokenSet;
    if(typeof cfg.enabled==="boolean") enabled=cfg.enabled;
    if(typeof cfg.nativeEnabled==="boolean")nativeEnabled=cfg.nativeEnabled;
    source=cfg.source||(configured&&enabled?"api":nativeEnabled?"native":"none");
    // GET.enabled also covers the built-in path when a saved token is disabled.
    if(cfg.source)enabled=source==="api";
    $("yhSource").textContent=source==="native"?"Через станцию":source==="api"?"Яндекс · Прямой API":"Яндекс · Умный дом";
    connected=source==="native"||source==="api";
    $("yhNative").checked=nativeEnabled;
    $("yiotBadge").textContent=source==="api"?"Прямой API":source==="native"?"Через станцию":"Отключено";
    $("yiotBadge").className=connected?"badge ok":"badge";
    $("yiotEnabled").checked=enabled&&source==="api";
    $("yhEnabledRow").hidden=!configured;
    $("btnYiotClear").hidden=!configured;
    $("yhTokenLabel").textContent=configured?"Новый OAuth-токен":"OAuth-токен";
    $("yiotToken").placeholder=configured?"Сохранённый токен скрыт":"Вставьте токен";
  }
  function ask(title,body,ok,run) {
    if(changing||confirmBox.open)return;
    $("yhConfirmTitle").textContent=title;
    $("yhConfirmText").textContent=body;
    $("yhProceed").textContent=ok;
    confirmAction=run;
    confirmBox.showModal();
    $("yhCancel").focus();
  }
  $("yhCancel").onclick=()=>confirmBox.close();
  confirmBox.addEventListener("close",()=>{confirmAction=null;});
  $("yhProceed").onclick=()=>{
    const run=confirmAction;
    confirmAction=null;
    confirmBox.close();
    if(run)run();
  };
  $("yhClose").onclick=()=>dialog.close();
  $("yhSettings").onclick=$("yhSetup").onclick=openSettings;
  $("yhOpen").onclick=openHome;
  $("btnYiotRefresh").onclick=()=>load(true);
  $("yiotToken").oninput=()=>{$("btnYiotSave").disabled=!$("yiotToken").value.trim()||changing;};
  $("yhClient").oninput=()=>{
    const id=$("yhClient").value.trim();
    const href=H.authUrl(id);
    const link=$("yhAuthorize");
    if(href)link.href=href;
    else link.removeAttribute("href");
    link.setAttribute("aria-disabled",String(!href));
    $("yhClientHint").textContent=id&&!href?"Проверьте Client ID. Используйте 32 символа из свойств приложения.":"";
  };
  $("yhAuthorize").onclick=()=>setTimeout(()=>{
    $("yhClient").value="";
    $("yhClient").oninput();
  },0);
  window.addEventListener("pagehide",resetSecrets);
  async function saveConfig(body) {
    if(changing)return;
    ++generation;
    loading=false;
    changing=true;
    resetSecrets();
    $("yandexIotCard").inert=true;
    showConfigMessage(body.token?"Проверяю доступ…":"Сохраняю…");
    try {
      const result=await api("/api/yandex-iot/config","POST",body);
      if(result.ok!==true)throw result;
      configure(result);
      snapshot=null;stale=false;next=0;room="";section="devices";$("yhQuery").value="";
      $("yhContent").replaceChildren();
      $("yhOnboarding").open=false;
      showConfigMessage(body.clearToken?"Токен удалён со станции.":connected?
        "Готово. Устройства доступны в разделе «Дом».":"Подключение отключено.");
    } catch (e) {
      $("yiotEnabled").checked=enabled;
      $("yhNative").checked=nativeEnabled;
      showConfigMessage(H.message(e,"config"),true);
    } finally {
      delete body.token;
      changing=false;
      $("yandexIotCard").inert=false;
      if(visible)load(true);
    }
  }
  $("btnYiotSave").onclick=()=>{
    const token=$("yiotToken").value.trim();
    if (!token||changing)return;
    if(token.length>2048||/[\s:\/?#&=]/.test(token)) {
      resetSecrets();
      showConfigMessage("Вставьте только токен, без адреса страницы или префикса Bearer.",true);
      return;
    }
    saveConfig({token,enabled:true});
  };
  $("btnYiotClear").onclick=()=>ask("Удалить токен со станции?",
    "Управление этим домом через станцию отключится. Устройства и сценарии останутся в Яндексе.",
    "Удалить",()=>saveConfig({clearToken:true}));
  $("yhNative").onchange=()=>saveConfig({nativeEnabled:$("yhNative").checked});
  $("yiotEnabled").onchange=()=>saveConfig({enabled:$("yiotEnabled").checked});
  const byName=(a,b)=>a.name.localeCompare(b.name,"ru",{numeric:true,sensitivity:"base"});
  const isSwitchable=d=>H.hasPower(d)&&H.online(d)&&!stale&&!d.readOnly&&d.supportsOnOff!==false&&
    !H.feature(d,"on_off","on")?.readOnly;
  const titleOf=item=>item.name||"Без названия";
  const roomOf=item=>item.room||"Без комнаты";
  function typeFor(d) {
    if(d.scenario)return "scenario";
    if(d.group)return "group";
    if(H.isLight(d))return "light";
    if(d.type.includes("socket"))return "plug";
    if(/door|lock/.test(d.type))return "lock";
    if(/thermostat|conditioner|heater|humidifier/.test(d.type)||d.supportsTemp)return "climate";
    if(/curtain/.test(d.type))return "curtain";
    if(/speaker/.test(d.type))return "speaker";
    if(/media_device|tv/.test(d.type))return "tv";
    if(d.type.includes("switch"))return "switch";
    if(H.readings(d).some(p=>p.instance==="temperature"))return "thermometer";
    return H.isSensor(d)?"sensor":"other";
  }
  function objects(data) {
    const rooms=new Map(H.arr(data.rooms).filter(r=>r&&H.text(r.id)).map(r=>[r.id,H.text(r.name)]));
    return Object.fromEntries(profiles.map(([kind])=>[kind,H.arr(data[kind])
      .filter(x=>x&&H.text(x.id)).map(x=>({...x, id:H.text(x.id),name:H.text(x.name),type:H.text(x.type),
        roomId:H.text(x.roomId),room:H.text(x.room)||rooms.get(x.roomId)||"",
        group:kind==="groups",scenario:kind==="scenarios"})).sort(byName)]));
  }
  const memberNames=group=>H.arr(group.deviceIds).map(id=>snapshot.devices.find(d=>d.id===id)?.name).filter(Boolean);
  function confirmText(item,c,v) {
    const members=item.group?memberNames(item):[];
    const where=[item.household,item.room].filter(Boolean).map(s=>" · "+s).join("");
    const what=c.instance==="on"?(v?"Включить":"Выключить"):
      H.name(c.instance)+" — "+(c.instance==="rgb"?"#"+v.toString(16).padStart(6,"0"):H.display(c,v));
    return [titleOf(item)+where,what,
      item.group?(members.length?"Устройства группы: "+members.join(", "):"Команда затронет всю группу."):""].filter(Boolean).join("\n");
  }
  async function send(item,c,value) {
    if(changing||stale||!isHere()||!H.online(item)||item.readOnly||c?.readOnly||c?.randomAccess===false)return;
    if(dialog.open) dialog.close();
    changing=true;
    ++generation;
    loading=false;
    $("yhDashboard").inert=true;
    $("yhSettings").disabled=true;
    $("btnYiotRefresh").disabled=true;
    showMessage("Отправляю команду…");
    let feedback="", error=false;
    try {
      const action=item.scenario?{scenarioId:item.id}:H.command(item,c,value);
      const result=await api("/api/yandex-iot/action","POST",action);
      if(result.ok!==true||result.partial)throw result;
      feedback=item.scenario?"Сценарий запущен":"Команда принята";
    } catch(e) {
      error=true;
      feedback=H.message(e,"write");
    } finally {
      changing=false;
      $("yhDashboard").inert=false;
      $("yhSettings").disabled=false;
      $("btnYiotRefresh").disabled=false;
      if(visible){
        await load(true);
        if(!stale)showMessage(error?feedback:"",error);
        if(!error)showToast(feedback);
      }
    }
  }
  function act(item,c,v) {
    if(stale||changing||!H.online(item)||item.readOnly||c?.readOnly||c?.randomAccess===false)return;
    if(item.scenario) {
      ask("Запустить сценарий?", "«"+titleOf(item)+"»\nБудут выполнены все действия сценария.", "Запустить",()=>send(item));
    } else if(H.confirmed(item,c)) {
      ask(item.group?"Управлять группой?":"Применить изменение?",confirmText(item,c,v),"Подтвердить",()=>send(item,c,v));
    } else send(item,c,v);
  }
  function powerControl(d) {
    const value=H.power(d), power=H.feature(d,"on_off","on")||{type:H.pref+"on_off",instance:"on"};
    if(value===null) {
      const pair=el("div","yh-explicit");
      for(const [text,desired] of [["Вкл",true],["Выкл",false]]){
        const b=button(text,"",()=>act(d,power,desired));
        b.setAttribute("aria-label",text+" · "+titleOf(d));
        b.disabled=!isSwitchable(d);
        pair.append(b);
      }
      return pair;
    }
    const b=button("","yh-switch",()=>act(d,power,!value));
    b.setAttribute("role","switch");
    b.setAttribute("aria-label",titleOf(d)+" · "+roomOf(d));
    b.setAttribute("aria-checked",String(value));
    b.disabled=!isSwitchable(d);
    return b;
  }
  function rangeInput(d,c,inline=false) {
    const block=el("div","yh-range");
    const header=el("div","yh-row");
    const caption=el("span","",c.instance==="temperature"?"Целевая температура":H.name(c.instance));
    const read=el("output","",H.display(c));
    header.append(caption,read);block.append(header);
    if(!c.adjustable||stale||!H.online(d)||d.readOnly)return block;
    const slider=el("input");
    slider.type="range";slider.min=String(c.min);slider.max=String(c.max);slider.step=String(c.step);
    slider.value=String(c.value??c.min);
    slider.setAttribute("aria-label",caption.textContent+" · "+titleOf(d));
    slider.setAttribute("aria-valuetext",read.textContent);
    slider.classList.toggle("yh-no-level",c.value==null);
    const value=()=>Number(slider.value);
    const paint=()=>slider.style.setProperty("--progress",((value()-c.min)*100/(c.max-c.min))+"%");
    paint();
    slider.oninput=()=>{
      slider.classList.remove("yh-no-level");
      read.textContent=H.display(c,value());
      slider.setAttribute("aria-valuetext",read.textContent);
      paint();
    };
    slider.onchange=()=>{
      const v=value();
      if(c.value!==v)act(d,c,v);
      slider.value=String(c.value??c.min);
      read.textContent=H.display(c);
      slider.setAttribute("aria-valuetext",read.textContent);
      slider.classList.toggle("yh-no-level",c.value==null);
      paint();
    };
    block.append(slider);
    if(!inline) {
      const limits=el("div","yh-row yh-limits");
      limits.append(el("span","",H.display(c,c.min)),el("span","",H.display(c,c.max)));
      block.append(limits);
    }
    return block;
  }

  function moreControl(d,c) {
    const row=el("div","yh-ctrl");
    const t=c.type.slice(H.pref.length), key=c.instance;
    const blocked=stale||!H.online(d)||d.readOnly||c.readOnly;
    row.append(el("span","",H.name(key)));
    if (blocked) {
      row.append(el("strong","",H.display(c)));
      return row;
    }
    if(t==="toggle" && typeof c.value==="boolean"){
      const b=button(c.value?"Включено":"Выключено","btn",()=>act(d,c,!c.value));
      b.disabled=blocked;row.append(b);
    } else if((t==="mode"||key==="scene")&&H.arr(c.modes).length) {
      const select=el("select");
      select.setAttribute("aria-label",H.name(key));
      const modes=c.modes.filter(x=>H.text(x));
      if(!modes.includes(c.value))select.append(new Option("Выбрать",""));
      for(const v of modes)select.append(new Option(H.modeName(v),v));
      select.value=modes.includes(c.value)?c.value:"";select.disabled=blocked;
      select.onchange=()=>{
        if(select.value)act(d,c,select.value);
        select.value=modes.includes(c.value)?c.value:"";
      };
      row.append(select);
    } else if(t==="color_setting"&&key==="rgb") {
      const swatch=el("input");
      const rgb=H.number(c.value)?"#"+c.value.toString(16).padStart(6,"0"):"#ffffff";
      swatch.type="color";swatch.value=rgb;swatch.disabled=blocked;
      swatch.setAttribute("aria-label","Цвет света");
      swatch.onchange=()=>{act(d,c,parseInt(swatch.value.slice(1),16));swatch.value=rgb;};
      row.append(swatch);
    } else if((t==="range"||t==="color_setting"&&key==="temperature_k")&&H.number(c.min)&&H.number(c.max)&&c.max>c.min) {
      return rangeInput(d,{...c,step:c.precision>0?c.precision:1,adjustable:c.randomAccess!==false&&!blocked});
    } else if(c.value!=null)row.append(el("strong","",H.display(c)));
    else return null;
    return row;
  }

  function detail(d) {
    $("yhDialogTitle").textContent=titleOf(d);
    const body=$("yhBody");
    body.replaceChildren(el("p","yh-meta",[d.group?"Группа":"",d.household,d.room,H.status(d),d.readOnly?"Только просмотр":""].filter(Boolean).join(" · ")));
    if(!H.online(d))body.append(el("p","yh-dim","Нет связи с устройством. Показаны последние доступные данные."));
    if(H.hasPower(d)&&!d.readOnly&&d.supportsOnOff!==false) {
      const line=el("div","yh-ctrl");
      line.append(el("span","","Питание"),powerControl(d));
      body.append(line);
    }
    const instance=d.type==="devices.types.light"?"brightness":
      d.type==="devices.types.thermostat.ac"?"temperature":"";
    if(source==="native" && instance && !d.group && !d.readOnly && !stale &&
        H.online(d) && d.supportsOnOff===true && d.hasOn===true) {
      const row=el("div","yh-ctrl yh-ask");
      const output=el("span","yh-meta");
      output.setAttribute("role","status");
      const ask=button(instance==="brightness"?"Узнать яркость":"Узнать температуру","btn",async()=>{
        if(ask.disabled || !dialog.open || !isHere() || source!=="native")return;
        ask.disabled=true;
        output.textContent="Проверяю…";
        try {
          const result=await api("/api/yandex-iot/reading","POST",{device_id:d.id,instance});
          if(!result?.ok || result.deviceId!==d.id || result.instance!==instance || !H.number(result.value))
            throw new Error();
          output.textContent=H.display(result);
        } catch {
          output.textContent="Нет точного ответа";
        } finally { ask.disabled=false; }
      });
      row.append(ask,output);
      body.append(row);
    }
    for(const key of ["brightness","temperature"]){
      const c=H.range(d,key);
      if(c)body.append(rangeInput(d,c));
    }
    for(const c of H.features(d)){
      if(!c.instance || ["on","brightness","temperature"].includes(c.instance))continue;
      const control=moreControl(d,c);
      if(control)body.append(control);
    }
    for(const p of H.readings(d)){
      const line=el("div","yh-ctrl");
      const temperature=p.instance==="temperature" && H.range(d,"temperature");
      line.append(el("span","",temperature?"Температура сейчас":H.name(p.instance)),el("strong","",H.display(p)));
      body.append(line);
    }
    if(d.group) {
      const members=memberNames(d);
      if(members.length)body.append(el("p","yh-meta","В группе · "+members.join(", ")));
    }
    if(body.childElementCount===1&&!d.readOnly)body.append(el("p","yh-dim","Нет доступных показаний или команд."));
    if(!dialog.open)dialog.showModal();
  }
  function card(d) {
    const type=typeFor(d);
    const tile=el("article","yh-tile");
    tile.dataset.kind=type;
    tile.dataset.power=H.power(d)===true?"on":H.power(d)===false?"off":"unknown";
    tile.classList.toggle("yh-offline",!H.online(d));
    const top=el("div","yh-row");
    const symbol=el("span","yh-symbol");
    symbol.append(icon(type));
    top.append(symbol);
    if(H.hasPower(d)&&H.online(d)&&!d.readOnly&&d.supportsOnOff!==false)top.append(powerControl(d));
    tile.append(top);
    const inspect=button("","yh-inspect",()=>detail(d));
    inspect.append(el("span","yh-name",titleOf(d)),icon("chevron"));
    tile.append(inspect);
    const described=el("div","yh-description");
    const props=H.readings(d);
    const [main,...others]=props.filter(p=>p.value!=null);
    const temp=H.range(d,"temperature");
    const dimmer=H.range(d,"brightness");
    if (H.online(d)&&!H.hasPower(d)&&main) {
      described.append(el("strong","yh-reading",H.display(main)),el("span","yh-unit",H.name(main.instance)));
    } else described.append(el("span","",H.status(d)));
    if(d.readOnly)described.append(el("span","","Только просмотр"));
    if(d.group) {
      const n=H.arr(d.deviceIds).length;
      if(n)described.append(el("span","",H.plural(n,"устройство","устройства","устройств")));
    }
    tile.append(described);
    if(H.online(d)) {
      if(dimmer&&dimmer.value!=null)tile.append(rangeInput(d,dimmer,true));
      else if(temp&&temp.value!=null){
        const target=el("div","yh-target");
        target.append(el("span","","Цель"),el("strong","",H.display(temp)));
        tile.append(target);
      }
      const obs=H.hasPower(d)?props:others;
      if(obs.length&&!dimmer){
        const readings=el("div","yh-small-readings");
        for (const p of obs.slice(0,2))readings.append(el("span","",H.name(p.instance)+" · "+H.display(p)));
        tile.append(readings);
      }
    }
    return tile;
  }

  function roomKey(d) {
    // Rooms with the same title can belong to different households.
    return d.roomId?"id:"+d.roomId:d.room?"name:"+d.room:"unassigned";
  }
  function scenarioCard(s) {
    const b=button("","yh-tile yh-scenario",()=>act(s));
    b.disabled=stale||!!s.readOnly;
    const symbol=el("span","yh-symbol");
    symbol.append(icon("scenario"));
    b.append(symbol,el("span","yh-name",titleOf(s)),icon("play"));
    return b;
  }
  function entries() {
    const content=$("yhContent");
    const query=$("yhQuery").value.trim().toLowerCase().replace(/ё/g,"е");
    const rows=snapshot[section].filter(d=>
      (section==="scenarios"||!room||room===roomKey(d))&&
      (!query||[d.name,d.room,d.household,...H.arr(d.aliases),...memberNames(d)].join(" ").toLowerCase().replace(/ё/g,"е").includes(query)));
    content.replaceChildren();
    content.classList.remove("yh-paired");
    if(!rows.length){
      const empty=el("div","yh-empty");
      empty.append(el("h3","",query?"Ничего не найдено":"Здесь пока пусто"));
      empty.append(el("p","",query?"Попробуйте другое название или выберите другую комнату.":
        source==="native"?"Станция пока не передала список. Обновите его вручную.":"Добавьте устройства, группы или сценарии в приложении «Дом с Алисой» и обновите список."));
      content.append(empty);
      return;
    }
    const partitions=new Map();
    for(const item of rows){
      const key=item.scenario?"all":roomKey(item);
      if(!partitions.has(key))partitions.set(key,[]);
      partitions.get(key).push(item);
    }
    const compact=partitions.size>1&&partitions.size<=3&&rows.length<=5&&
      [...partitions.values()].every(group=>group.length<=2);
    content.classList.toggle("yh-paired",compact);
    const byRoom=(a,b)=>Number(roomKey(a[0])==="unassigned")-Number(roomKey(b[0])==="unassigned")||
      roomOf(a[0]).localeCompare(roomOf(b[0]),"ru");
    const rank=d=>!H.online(d)?3:!d.readOnly?0:H.readings(d).length?1:2;
    for(const values of [...partitions.values()].sort(byRoom)) {
      const group=el("section","yh-room");
      const grid=el("div","yh-grid");
      if(compact)group.style.setProperty("--columns",String(values.length));
      if(section!=="scenarios"){
        const title=el("h3","",roomOf(values[0]));
        title.append(el("small","",String(values.length)));
        group.append(title);
      }
      if(section!=="scenarios") values.sort((a,b)=>rank(a)-rank(b)||byName(a,b));
      for(const d of values)grid.append(d.scenario?scenarioCard(d):card(d));
      group.append(grid);
      content.append(group);
    }
  }
  function draw() {
    if(!snapshot)return;
    const tabs=profiles.filter(([key])=>source!=="native"||key==="devices"||snapshot[key].length);
    if(!tabs.some(([key])=>key===section))section="devices";
    const rows=snapshot[section];
    const devices=snapshot.devices;
    const active=devices.filter(x=>H.power(x)===true).length;
    const offline=devices.filter(x=>!H.online(x)).length;
    $("yhHeadline").textContent=H.plural(devices.length,"устройство","устройства","устройств");
    const summary=$("yhSummary");
    summary.replaceChildren();
    const roomCount=new Set(devices.filter(d=>d.roomId||d.room).map(roomKey)).size;
    const intro=[H.plural(roomCount,"комната","комнаты","комнат")];
    if(active)intro.push(active+" включено");
    if(offline)intro.push(offline+" вне сети");
    for(const s of intro)summary.append(el("span","",s));
    const views=$("yhViews"),rooms=$("yhRooms");
    views.replaceChildren();
    views.hidden=tabs.length===1;
    const compact=tabs.length===1&&devices.length<=5;
    $("yhQuery").closest(".yh-toolbar").hidden=compact;
    if(compact)$("yhQuery").value="";
    $("yhScope").hidden=source!=="native";
    for(const [k,name] of tabs) {
      const b=button(name,"",()=>{
        section=k;room="";$("yhQuery").value="";draw();
        views.querySelector('[aria-pressed=true]')?.focus({preventScroll:true});
      });
      b.setAttribute("aria-pressed",String(k===section));
      views.append(b);
    }
    const choices=new Map();
    for(const d of rows)choices.set(roomKey(d),roomOf(d));
    if(!choices.has(room))room="";
    rooms.replaceChildren();
    rooms.hidden=section==="scenarios"||choices.size<2;
    const options=[["","Весь дом"],...[...choices].sort((a,b)=>
      Number(a[0]==="unassigned")-Number(b[0]==="unassigned")||a[1].localeCompare(b[1],"ru"))];
    for(const [key,name] of options){
      const b=button(name,"",()=>{
        room=key;
        for(const target of rooms.children)target.setAttribute("aria-pressed",String(target===b));
        entries();
      });
      b.setAttribute("aria-pressed",String(room===key));
      rooms.append(b);
    }
    entries();
  }
  function empty() {
    snapshot=null;
    $("yhDashboard").hidden=true;
    $("yhSetup").hidden=false;
    $("yhSource").textContent="Яндекс · Умный дом";
    $("yhSummary").textContent="Выберите подключение через станцию или прямой API в настройках.";
    $("yhHeadline").textContent="Управление отключено";
    $("yhContent").replaceChildren();
    $("yhRooms").replaceChildren();
    showMessage("");
  }

  async function load(force=false) {
    if(!isHere()||changing||loading||dialog.open||confirmBox.open||(!force&&Date.now()<next))return;
    if(!force&&$("yhContent").contains(document.activeElement))return;
    const seq=++generation;
    loading=true;
    $("btnYiotRefresh").disabled=true;
    $("yaHome").setAttribute("aria-busy","true");
    if(force||!snapshot)showMessage(source==="api"?"Обновляю данные…":"Станция запрашивает устройства. Это может занять до 10 секунд.");
    try {
      const result=await api("/api/yandex-iot/status"+(force?"?refresh=1":""));
      if(seq!==generation || !visible)return;
      configure(result);
      if(result.ok!==true)throw result;
      if(!connected) {empty();return;}
      if(!Array.isArray(result.devices))throw new Error();
      const model=objects(result);
      // A late background refresh must not replace the input under the user's finger.
      if(dialog.open||confirmBox.open||(!force&&$("yhContent").contains(document.activeElement)))return;
      stale=false;
      snapshot=model;
      $("yhDashboard").hidden=false;
      $("yhSetup").hidden=true;
      showMessage("");
      draw();
      footer.textContent="Обновлено в "+new Date().toLocaleTimeString("ru-RU",{hour:"2-digit",minute:"2-digit"});
    } catch (e) {
      if(seq!==generation||!visible)return;
      stale=true;
      if(snapshot)draw();
      else {
        $("yhHeadline").textContent="Дом недоступен";
        $("yhSummary").textContent="Сейчас нет свежих данных";
        $("yhSetup").hidden=false;
        $("yhDashboard").hidden=true;
      }
      showMessage((source==="native"?"Станция не смогла обновить дом. Повторите запрос.":H.message(e))+
        (snapshot?" Показаны последние данные, управление приостановлено.":""),true);
    } finally {
      if(seq===generation){
        loading=false;
        $("btnYiotRefresh").disabled=false;
        $("yaHome").removeAttribute("aria-busy");
        next=source==="api"?Date.now()+18000:Infinity;
      }
    }
  }
  $("yhQuery").oninput=()=>{if(snapshot)entries();};
  function view(tab,index,midi) {
    const home=tab==="home"&&index===1&&!midi;
    const settings=tab==="system"&&(index===4||index===0)&&!midi;
    if(settingsVisible&&!settings)resetSecrets();
    settingsVisible=settings;
    if(home===visible)return;
    visible=home;
    clearInterval(timer);
    if(!visible){
      ++generation;
      loading=false;
      $("btnYiotRefresh").disabled=false;
      $("yaHome").removeAttribute("aria-busy");
      if(dialog.open)dialog.close();
      if(confirmBox.open)confirmBox.close();
      return;
    }
    next=0;
    load();
    timer=setInterval(()=>{if(source==="api"&&isHere())load();},6000);
  }
  document.addEventListener("visibilitychange",()=>{if(isHere()&&(!snapshot||source==="api"))load();});
  return {view,configure};
};
