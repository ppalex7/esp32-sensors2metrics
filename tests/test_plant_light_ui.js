// Run from the repository root with Node.js. No browser or external packages required.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

const elements = new Map();
const document = {getElementById(id) {
  if (!elements.has(id)) elements.set(id, {
    value: '', disabled: true, events: {},
    addEventListener(type, fn) { this.events[type] = fn; }
  });
  return elements.get(id);
}};
const el = id => document.getElementById(id);
const requests = [];
let state = {automatic:true,on_minute:480,off_minute:1200,clock_ready:false,output_on:false,fading:false,brightness_percent:0,local_time:null};
const context = vm.createContext({document, AbortSignal, fetch: async (url, options) => {
  const body = JSON.parse(options.body);
  requests.push({url, body});
  if (url.endsWith('/settings')) state = {...state, ...body};
  if (url.endsWith('/manual')) state = {...state,output_on:body.on,fading:true};
  return {ok:true,json:async () => ({plant_lighting:state})};
}});
// Omit the initial sensor polling call; exercise the lighting UI directly.
const script = fs.readFileSync('main/index.html', 'utf8').match(/<script>([\s\S]*?)<\/script>/)[1];
vm.runInContext(script.replace(/\brefresh\(\);\s*$/, ''), context);
const show = data => {context.data = data;vm.runInContext('showLighting(data)', context);};
const idle = () => new Promise(resolve => setImmediate(resolve));

(async () => {
  show({});
  assert.equal(el('plant-lighting').hidden, true);
  show({plant_lighting:state});
  assert.equal(el('plant-lighting').hidden, false);
  assert.equal(el('light-on-time').value, '08:00');
  assert.equal(el('light-on').disabled, true);
  assert.equal(el('light-off').disabled, true);

  // Changes are staged, even across a status poll, and manual buttons stay locked until Save.
  el('light-mode').value = 'manual';
  el('light-mode').events.input();
  el('light-on-time').value = '07:30';
  el('light-on-time').events.input();
  show({plant_lighting:state});
  assert.equal(el('light-on-time').value, '07:30');
  assert.equal(el('light-off').disabled, true);
  el('light-settings').events.submit({preventDefault(){}});
  await idle();
  assert.deepEqual(requests[0], {url:'/api/plant-light/settings',body:{automatic:false,on_minute:450,off_minute:1200}});
  assert.equal(el('light-on').disabled, true); // NTP not ready
  assert.equal(el('light-off').disabled, false);

  state = {...state,clock_ready:true,local_time:'08:00:00 +0300'};
  show({plant_lighting:state});
  assert.equal(el('light-on').disabled, false);
  el('light-on').events.click();
  await idle();
  assert.deepEqual(requests[1], {url:'/api/plant-light/manual',body:{on:true}});
  assert.match(el('light-status').textContent, /Output: Fading on \(0% PWM\)/);

  state = {...state,brightness_percent:50};
  show({plant_lighting:state});
  assert.match(el('light-status').textContent, /Fading on \(50% PWM\)/);
  assert.equal(el('light-off').disabled, false); // Reversal is available during the transition.
  el('light-off').events.click();
  await idle();
  assert.deepEqual(requests[2], {url:'/api/plant-light/manual',body:{on:false}});
  assert.match(el('light-status').textContent, /Fading off \(50% PWM\)/);
  state = {...state,fading:false,brightness_percent:0};
  show({plant_lighting:state});
  assert.match(el('light-status').textContent, /Output: OFF \(0% PWM\)/);

  // An overnight interval cannot be saved.
  el('light-on-time').value = '21:00';
  el('light-settings').events.submit({preventDefault(){}});
  await idle();
  assert.equal(requests.length, 3);
  assert.match(el('light-result').textContent, /earlier than off time/);
})().catch(error => {console.error(error);process.exitCode = 1;});
