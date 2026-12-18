const assert = require('node:assert/strict');
const Pads = require('../../runtime/web/gamepads.js');
const pad = ({count = 17, press = [], ...over} = {}) => ({
  index: 0, id: 'pad', connected: true, mapping: 'standard', axes: [0, 0, 0, 0],
  buttons: Array.from({length: count}, (_, i) => ({pressed: press.includes(i), value: 0})), ...over});

assert.deepEqual(Pads.identify('DualSense Wireless Controller (STANDARD GAMEPAD Vendor: 054c Product: 0ce6)'),
  {vendor: 0x054c, product: 0x0ce6, name: 'DualSense Wireless Controller'});
assert.deepEqual(Pads.identify('18d1-9400-Google LLC Stadia Controller'),
  {vendor: 0x18d1, product: 0x9400, name: 'Google LLC Stadia Controller'});
assert.deepEqual(Pads.identify('Xbox Wireless Controller Extended Gamepad'),
  {vendor: 0, product: 0, name: 'Xbox Wireless Controller Extended Gamepad'});

assert.equal(Pads.read(pad({press: [0, 12]})).buttons, 1 | 1 << 12);
const trigger = pad();
trigger.buttons[7].value = 0.2;
assert.equal(Pads.read(trigger).buttons, 1 << 7, 'a light trigger pull counts, as in the other hosts');

// No layout from the browser: PlayStation order, D-pad on axis 9, right stick on axes 2 and 5.
const raw = Pads.read(pad({mapping: '', count: 12, press: [1], axes: [0, 0, 0.5, 0, 0, -0.5, 0, 0, 0, -1]}));
assert.equal(raw.buttons, 1 | 1 << 12);
assert.deepEqual(raw.axes, [0, 0, 0.5, -0.5]);
assert.equal(Pads.hat(9 / 7), 0, 'centred');
assert.equal(Pads.hat(1 / 7), 2);
assert.equal(Pads.hat(-5 / 7), 1 | 8);
assert.equal(Pads.hat(1), 1 | 4);
assert.equal(Pads.read(pad({mapping: '', count: 16, press: [3]})).buttons, 1 << 2, 'Android order: 3 is the left one');
assert.equal(Pads.read(pad({mapping: '', count: 12, axes: [0, 0, 0, 0, -1, 0]})).buttons, 1 << 14, 'Linux D-pad');

const state = {};
const a = over => pad({index: 0, id: 'a', ...over}), b = over => pad({index: 1, id: 'b', ...over});
assert.equal(Pads.choose([null, a(), b()], state).id, 'a');
assert.equal(Pads.choose([a(), b({press: [0]})], state).id, 'b', 'the pad in use takes over');
assert.equal(Pads.choose([a(), b()], state).id, 'b', 'and stays');
assert.equal(Pads.choose([a({press: [0]}), b({axes: [1, 0, 0, 0]})], state).id, 'a', 'a button beats a stick');
assert.equal(Pads.choose([a({connected: false})], state), null);
const odd = over => pad({id: 'odd', mapping: '', count: 12, axes: [1, 1, 0, 0], ...over});
assert.equal(Pads.choose([odd()], state), null, 'an unknown device waits for a button');
assert.equal(Pads.choose([odd({press: [1]})], state).id, 'odd');
assert.equal(Pads.choose([odd()], state).id, 'odd');
assert.equal(Pads.choose([], state), null);
assert.equal(Pads.choose([odd()], state), null, 'and waits again after a reconnect');
console.log('Browser controller ids, guessed layouts and pad choice passed');
