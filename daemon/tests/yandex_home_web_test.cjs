// Run with node --test daemon/tests/yandex_home_web_test.cjs
// No account, network or browser storage. All station calls are injected below.
"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const ui = path.join(__dirname, "../web_ui");
const script = fs.readFileSync(path.join(ui,"yandex-home.js"),"utf8");

function make() {
  const elements = new Map(), intervals = new Map();
  class Element {
    constructor() {
      this.children=[]; this.listeners={}; this.attrs={}; this.classList={toggle(){},remove(){},contains:()=>true};
      this.textContent="";this.value="";this.open=false;
    }
    append(...children){this.children.push(...children);}
    replaceChildren(...children){this.children=children;}
    addEventListener(type,fn){this.listeners[type]=fn;}
    setAttribute(k,v){this.attrs[k]=v;}
    removeAttribute(k){delete this.attrs[k];}
    showModal(){this.open=true;}
    close(){this.open=false;this.listeners.close?.();}
    contains(){return false;}
    getClientRects(){return [1];}
    closest(){return this;}
    focus(){}
  }
  const $ = id=>{
    if(!elements.has(id))elements.set(id,new Element());
    return elements.get(id);
  };
  const window=new Element(),document=new Element();
  Object.assign(document,{visibilityState:"visible",body:new Element(),getElementById:$,
    createElement:()=>new Element(),createElementNS:()=>new Element()});
  const H=vm.runInNewContext(script+"\nYandexHouse",{
    window,document,setInterval(fn){const id=Symbol();intervals.set(id,fn);return id;},
    clearInterval(id){intervals.delete(id);}
  });
  const calls=[];
  let info={ok:true,source:"native",nativeEnabled:true,enabled:true,tokenSet:false,devices:[],groups:[],scenarios:[]};
  const controller=window.createYandexHouse({
    api:async (url,method="GET",body)=>{
      calls.push({url,method,keys:body&&Object.keys(body)});
      return info;
    },showToast(){},openSettings(){},openHome(){}
  });
  return {H,controller,calls,$,document,intervals,setInfo:obj=>{info=obj;}};
}
const tick=()=>new Promise(resolve=>setImmediate(resolve));

test("native and API power, absent state, offline and zero readings stay distinct",()=>{
  const {H}=make();
  const lamp={supportsOnOff:true,on:false,state:"unknown"};
  assert.equal(H.status({...lamp,hasOn:true}),"Выключено");
  assert.equal(H.status({...lamp,hasOn:false}),"Нет данных");
  assert.equal(H.status({...lamp,on:true,state:"offline"}),"Нет связи");
  assert.equal(H.power({...lamp,on:true,state:"offline"}),null);
  assert.equal(H.status({...lamp,on:true,hasOn:true}),"Включено");
  assert.equal(H.display({instance:"temperature",value:0,unit:"unit.temperature.celsius"}),"0 °C");
  assert.equal(H.display({instance:"humidity"}),"Нет данных");
  assert.equal(H.display({instance:"water_leak",value:"dry"}),"Сухо");
});

test("temperature and brightness controls respect API limits and read-only flags",()=>{
  const {H}=make();
  const d={supportsTemp:true,capabilities:[{type:H.pref+"range",instance:"temperature",min:16,max:29,precision:.5}]};
  const t=H.range(d,"temperature");
  assert.deepEqual([t.min,t.max,t.step,t.value,t.adjustable],[16,29,.5,null,true]);
  assert.equal(H.range({supportsTemp:true},"temperature").adjustable,false);
  assert.equal(H.range({supportsBrightness:true},"brightness").max,100);
  assert.equal(H.range({...d,readOnly:true},"temperature").adjustable,false);
  d.capabilities[0].randomAccess=false;
  assert.equal(H.range(d,"temperature").adjustable,false);
});

test("scenarios, groups, uncertain states and actuators require explicit confirmation",()=>{
  const {H}=make();
  const d={id:"lamp1",type:"devices.types.light",hasOn:true,on:true};
  const c={type:H.pref+"on_off",instance:"on"};
  assert.equal(H.confirmed(d,c),false);
  for(const item of [{...d,group:true},{...d,scenario:true},{...d,hasOn:false},{...d,type:"devices.types.socket"}])
    assert.equal(H.confirmed(item,c),true);
  assert.deepEqual({...H.command(d,c,false)},{deviceId:"lamp1",type:c.type,instance:"on",value:false});
  assert.deepEqual({...H.command({...d,group:true},c,true)},{groupId:"lamp1",type:c.type,instance:"on",value:true});
  assert.match(H.message({partial:true},"write"),/часть/);
  assert.doesNotMatch(H.message({status:403,error:"SECRET"}),/SECRET/);
});

test("authorization URL accepts only a public application ID and uses the Yandex verification page",()=>{
  const {H}=make();
  const id="a0".repeat(16);
  const u=new URL(H.authUrl(id));
  assert.equal(u.origin,"https://oauth.yandex.ru");
  assert.equal(u.pathname,"/authorize");
  assert.equal(u.searchParams.get("client_id"),id);
  assert.equal(u.searchParams.get("redirect_uri"),"https://oauth.yandex.ru/verification_code");
  for (const bad of [id+"&redirect_uri=bad", "https://example.invalid/", "y0_"+id, ""])
    assert.equal(H.authUrl(bad),"");
});

test("native inventory runs only on visible home and manual refresh, never idle or hidden",async()=>{
  const {calls,controller,$,document,intervals}=make();
  controller.view("system",4,false);
  controller.view("home",2,false);
  document.visibilityState="hidden";
  controller.view("home",1,false);
  for(const fn of intervals.values())fn();
  await tick();
  assert.equal(calls.length,0);
  document.visibilityState="visible";document.listeners.visibilitychange();
  await tick();
  assert.equal(calls.length,1);
  assert.equal(calls[0].url,"/api/yandex-iot/status");
  assert.equal($("yhSource").textContent,"Через станцию");
  assert.equal($("yhDashboard").hidden,false);
  assert.equal($("yhViews").hidden,true);
  for(const fn of intervals.values())fn();
  await tick();
  assert.equal(calls.length,1);
  $("btnYiotRefresh").onclick();
  await tick();
  assert.equal(calls[1].url,"/api/yandex-iot/status?refresh=1");
  controller.view("overview",0,false);
  assert.equal(intervals.size,0);
  document.listeners.visibilitychange();
  await tick();
  assert.equal(calls.length,2);
});

test("optional token leaves the input immediately and is posted only to the local config endpoint",async()=>{
  const {controller,calls,$}=make();
  controller.view("system",4,false);
  $("yiotToken").value="synthetic-local-test";
  $("btnYiotSave").onclick();
  assert.equal($("yiotToken").value,"");
  await tick();
  assert.equal(calls.length,1);
  assert.equal(calls[0].url,"/api/yandex-iot/config");
  assert.equal(calls[0].method,"POST");
  assert.deepEqual(calls[0].keys,["token","enabled"]);
  $("yiotToken").value="unsent";
  controller.view("music",1,false);
  assert.equal($("yiotToken").value,"");
  assert.doesNotMatch(script,/\b(localStorage|sessionStorage|console\.)/);
});
