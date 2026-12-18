// Browser controllers: the ids inside the Gamepad API's name, a layout for pads the browser has none for, and which of
// several pads plays. No DOM: player.js samples the pads, scripts/tests/web_gamepad_cases.js tests this file.
// The button order everywhere is the API's "standard" one: A B X Y LB RB LT RT Back Start LS RS up down left right.
const DrakanGamepads = {
  // Chrome: "Name (STANDARD GAMEPAD Vendor: 054c Product: 0ce6)", Firefox: "054c-0ce6-Name", Safari: only a name.
  identify(id) {
    const text = String(id || '');
    let m = /vendor:\s*([0-9a-f]{1,4})\s+product:\s*([0-9a-f]{1,4})/i.exec(text);
    if (m) return {vendor: parseInt(m[1], 16), product: parseInt(m[2], 16), name: text.replace(/\s*\([^(]*$/, '')};
    m = /^([0-9a-f]{1,4})-([0-9a-f]{1,4})-(.*)$/i.exec(text);
    if (m) return {vendor: parseInt(m[1], 16), product: parseInt(m[2], 16), name: m[3]};
    return {vendor: 0, product: 0, name: text};
  },
  // Eight directions from -1 (up) clockwise to 1 (up left); a centred one is outside that range.
  hat(value) {
    if (!(value >= -1.05 && value <= 1.05)) return 0;
    return [1, 9, 8, 10, 2, 6, 4, 5][Math.round((value + 1) * 3.5)]; // bits: up, down, left, right
  },
  read(pad) {
    const down = i => !!pad.buttons[i] && (pad.buttons[i].pressed || pad.buttons[i].value > 0.5);
    const axis = i => Number.isFinite(pad.axes[i]) ? pad.axes[i] : 0;
    let buttons = 0;
    if (pad.mapping === 'standard') {
      for (let i = 0; i < 16; ++i) if (down(i)) buttons |= 1 << i;
      for (const i of [6, 7]) if (pad.buttons[i]?.value > 30 / 255) buttons |= 1 << i;
      return {buttons, axes: [axis(0), axis(1), axis(2), axis(3)]};
    }
    // As ControllerMapping::guess: 15 or more buttons = the Android order, fewer = the PlayStation order.
    const order = pad.buttons.length >= 15 ? [0, 1, 3, 4, 6, 7, 8, 9, 10, 11, 13, 14]
                                           : [1, 2, 0, 3, 4, 5, 6, 7, 8, 9, 10, 11];
    order.forEach((from, to) => { if (down(from)) buttons |= 1 << to; });
    // Windows and macOS number the axes by kind (Z = 2, Rz = 5, the D-pad = 9), Linux by rank with the D-pad last.
    const byKind = pad.axes.length >= 10;
    if (byKind) buttons |= this.hat(axis(9)) << 12;
    else if (pad.axes.length >= 6) {
      const x = axis(pad.axes.length - 2), y = axis(pad.axes.length - 1);
      buttons |= ((y < -0.5 ? 1 : y > 0.5 ? 2 : 0) | (x < -0.5 ? 4 : x > 0.5 ? 8 : 0)) << 12;
    }
    return {buttons, axes: [axis(0), axis(1), axis(2), axis(byKind ? 5 : 3)]};
  },
  // The pad that plays, as choosePad in input/PadChoice.h. A device without a standard layout may be anything with an
  // axis, so it counts after its first button press. `state` is the caller's, {} at first.
  choose(list, state) {
    const known = state.trusted || new Set(), trusted = new Set(), pads = [];
    for (const pad of Array.from(list || [])) {
      if (!pad || !pad.connected) continue;
      const sample = this.read(pad), key = pad.index + ':' + pad.id;
      const pressed = pad.buttons.some(b => b.pressed);
      if (pad.mapping !== 'standard' && !pressed && !known.has(key)) continue;
      trusted.add(key);
      const stick = i => Math.hypot(sample.axes[i], sample.axes[i + 1]) > 0.25;
      pads.push({key, id: pad.id, ...sample, used: sample.buttons !== 0 || stick(0) || stick(2)});
    }
    state.trusted = trusted;
    const own = pads.find(p => p.key === state.current);
    const chosen = own?.used ? (own.buttons ? own : pads.find(p => p.buttons) || own)
                             : pads.find(p => p.used) || own || pads[0] || null;
    state.current = chosen?.key;
    return chosen;
  },
};
if (typeof module !== 'undefined') module.exports = DrakanGamepads;
