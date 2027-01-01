// CS:GO Project: grenade throws from pro match recordings, for the NADR
// warm-up mode's ready-made lineups (30 Nov 2026).
//
// For every grenade thrown in a live round it writes one JSON line: where the
// thrower stood and looked, how they threw it (standing, crouching, walking,
// running, jumping; left click, both buttons or right click), the path it
// flew and where it ended, and whether it hit something on its way up (a
// ceiling or the sky). The game has no sky for grenades to bounce off, so
// those throws are left out of the lineups later (make_lineups.py).
//
// For a running, walking or running jump throw it also writes the run up:
// where the player stood still before setting off, how long and how far they
// moved, and which keys that was (forward, or forward and to one side ...),
// so the lineup can show where to start and where to let go.
//
//   npm install demofile@2   (once, in this folder)
//   node nade_throws.js <recording.dem> [more.dem ...] >> throws.jsonl
'use strict';
const fs = require('fs');
const path = require('path');
const { DemoFile } = require('demofile');

const NADE_GRAVITY = 320; // 0.4 of the world's gravity (800)

// Rounds a number.
const round = (v, n) => Math.round(v * n) / n;
const vec = (v) => [round(v.x, 10), round(v.y, 10), round(v.z, 10)];

function eyePitch(p) { return p > 180 ? p - 360 : p; }

// The game turns the eye's pitch into the throw's pitch (CBaseCSGrenade::
// ThrowGrenade); this goes back the other way.
function eyeFromThrowPitch(t) { return t >= -10 ? (t + 10) * 90 / 100 : (t + 10) * 90 / 80; }

// Reads the grenade throws out of a recording.
function readDemo(file) {
  return new Promise((resolve) => {
    const demo = new DemoFile();
    let live = false;
    let count = 0;
    const flying = new Map(); // entity index -> throw being followed
    const lastFire = new Map(); // user id -> { weapon, tick }
    let models = null;
    const trail = new Map(); // player entity index -> [[x, y, z, time], ...] for the last 2.5 seconds

    const kindOf = (ent) => {
      const cls = ent.serverClass.name;
      if (cls === 'CSmokeGrenadeProjectile') return 'smoke';
      if (cls === 'CMolotovProjectile') return 'fire';
      if (cls !== 'CBaseCSGrenadeProjectile') return '';
      try {
        if (!models) models = demo.stringTables.findTableByName('modelprecache');
        const idx = ent.getProp('DT_BaseEntity', 'm_nModelIndex');
        const name = models && models.entries[idx] ? String(models.entries[idx].entry) : '';
        if (name.includes('flashbang')) return 'flash';
        if (name.includes('frag')) return 'he';
      } catch (e) { /* fall through */ }
      return '';
    };

    demo.gameEvents.on('round_freeze_end', () => { live = true; });
    demo.gameEvents.on('round_end', () => { live = false; });

    demo.entities.on('create', (e) => {
      const ent = e.entity;
      if (!live) return;
      const kind = kindOf(ent);
      if (!kind) return;
      let thrower = null;
      try { thrower = demo.entities.getByHandle(ent.getProp('DT_BaseGrenade', 'm_hThrower')); } catch (err) { thrower = null; }
      if (!thrower || !thrower.eyeAngles || (thrower.teamNumber !== 2 && thrower.teamNumber !== 3)) return;
      const flags = (() => { try { return thrower.getProp('DT_BasePlayer', 'm_fFlags'); } catch (err) { return 0; } })();
      const t0 = demo.currentTick * demo.tickInterval;
      const runup = runUp(trail.get(thrower.index) || [], thrower.position, t0);
      flying.set(ent.index, {
        ent,
        t: {
          map: demo.header.mapName,
          proto: demo.header.networkProtocol,
          demo: path.basename(file),
          type: kind,
          side: thrower.teamNumber === 2 ? 't' : 'ct',
          feet: vec(thrower.position),
          pitch: round(eyePitch(thrower.eyeAngles.pitch), 1000),
          yaw: round(thrower.eyeAngles.yaw, 1000),
          duck: thrower.isDucked || thrower.isDucking || (flags & 2) !== 0,
          air: (flags & 1) === 0,
          vel: vec(thrower.velocity),
          run: runup,
        },
        pts: [],
      });
    });

    const close = (index) => {
      const f = flying.get(index);
      if (!f) return;
      flying.delete(index);
      if (finish(f.t, f.pts)) {
        process.stdout.write(JSON.stringify(f.t) + '\n');
        count++;
      }
    };

    demo.entities.on('beforeremove', (e) => close(e.entity.index));

    demo.on('tickend', (tick) => {
      const time = tick * demo.tickInterval;
      for (const pl of demo.players) {
        if (!pl || !pl.isAlive) continue;
        const p = pl.position;
        let list = trail.get(pl.index);
        if (!list) { list = []; trail.set(pl.index, list); }
        list.push([p.x, p.y, p.z, time]);
        while (list.length > 0 && time - list[0][3] > 2.5) list.shift();
      }
      for (const [index, f] of flying) {
        if (f.ent.isDeleted) { close(index); continue; }
        const p = f.ent.position;
        const last = f.pts[f.pts.length - 1];
        if (!last || Math.hypot(p.x - last[0], p.y - last[1], p.z - last[2]) > 0.5) f.pts.push([p.x, p.y, p.z, time]);
        // A smoke lies still for 18 seconds: once it has stopped for two, it is done.
        else if (last && time - last[3] > 2) close(index);
      }
    });

    demo.on('end', (e) => {
      for (const index of [...flying.keys()]) close(index);
      process.stderr.write(`${path.basename(file)}: ${count} throws${e && e.error ? ' (stopped: ' + e.error + ')' : ''}\n`);
      resolve();
    });

    demo.parseStream(fs.createReadStream(file));
  });
}

// The run up before a throw: from the last moment the player stood still
// (or 2.5 seconds back if they never did) to where they let go.
function runUp(list, now, t0) {
  if (list.length < 3) return null;
  let start = list[0];
  let still = false;
  // Speed is measured over a fifth of a second: the recording does not move
  // a player on every tick, so a single tick can look still.
  for (let i = list.length - 1; i > 0; i--) {
    const b = list[i];
    let j = i;
    while (j > 0 && b[3] - list[j][3] < 0.2) j--;
    const a = list[j];
    const dt = b[3] - a[3];
    if (dt < 0.15) break;
    if (Math.hypot(b[0] - a[0], b[1] - a[1]) / dt < 15) { start = b; still = true; break; }
  }
  const dist = Math.hypot(now.x - start[0], now.y - start[1]);
  return { start: [round(start[0], 10), round(start[1], 10), round(start[2], 10)], secs: round(t0 - start[3], 1000),
    dist: round(dist, 10), still };
}

// Works out the throw from the grenade's path. False when there is too little of it.
function finish(t, pts) {
  if (pts.length < 3) return false;
  const last = pts[pts.length - 1];
  t.land = [round(last[0], 10), round(last[1], 10), round(last[2], 10)];
  t.flight = round(last[3] - pts[0][3], 1000);
  t.top = round(Math.max(...pts.map((p) => p[2])), 10);
  t.path = pts.map((p) => [Math.round(p[0]), Math.round(p[1]), Math.round(p[2])]);

  // How it left the hand: the first step, with gravity taken off.
  const dt = pts[1][3] - pts[0][3];
  if (dt > 0 && dt < 0.2) {
    const v = [(pts[1][0] - pts[0][0]) / dt, (pts[1][1] - pts[0][1]) / dt, (pts[1][2] - pts[0][2]) / dt + 0.5 * NADE_GRAVITY * dt];
    const own = [v[0] - t.vel[0] * 1.25, v[1] - t.vel[1] * 1.25, v[2] - t.vel[2] * 1.25];
    const speed = Math.hypot(own[0], own[1], own[2]);
    t.speed = round(speed, 10);
    t.click = speed > 560 ? 'left' : speed > 320 ? 'both' : 'right';
    if (speed > 1) {
      let yaw = Math.atan2(own[1], own[0]) * 180 / Math.PI;
      if (yaw < 0) yaw += 360;
      t.yawV = round(yaw, 1000);
      t.pitchV = round(eyeFromThrowPitch(-Math.asin(own[2] / speed) * 180 / Math.PI), 1000);
    }
  }

  // Bounces: a change of speed gravity alone cannot explain. One on the way
  // up that sends it down (a ceiling or the sky) rules the throw out.
  t.bounces = 0;
  t.ceiling = false;
  for (let i = 2; i < pts.length; i++) {
    const a = pts[i - 2], b = pts[i - 1], c = pts[i];
    const d1 = b[3] - a[3], d2 = c[3] - b[3];
    if (d1 <= 0 || d2 <= 0 || d1 > 0.3 || d2 > 0.3) continue;
    const v1 = [(b[0] - a[0]) / d1, (b[1] - a[1]) / d1, (b[2] - a[2]) / d1];
    const v2 = [(c[0] - b[0]) / d2, (c[1] - b[1]) / d2, (c[2] - b[2]) / d2];
    const ez = v1[2] - NADE_GRAVITY * (d1 + d2) / 2;
    if (Math.hypot(v2[0] - v1[0], v2[1] - v1[1], v2[2] - ez) > 150) {
      t.bounces++;
      // Sent from going up to coming down while still going the same way
      // across: it hit something above it, not a wall.
      if (v1[2] > 60 && v2[2] < 0 && v1[0] * v2[0] + v1[1] * v2[1] > 0) t.ceiling = true;
    }
  }

  const ground = Math.hypot(t.vel[0], t.vel[1]);
  if (t.air && t.vel[2] > 50) t.how = ground > 120 ? 'runjump' : 'jump';
  else if (t.air) t.how = 'air';
  else if (ground > 150) t.how = 'run';
  else if (ground > 30) t.how = 'walk';
  else t.how = t.duck ? 'crouch' : 'stand';
  // Which keys the run up was: the way the player moved against the way they looked.
  if (ground > 30) {
    const move = Math.atan2(t.vel[1], t.vel[0]) * 180 / Math.PI;
    const off = ((move - t.yaw + 540) % 360) - 180; // + is to the left
    const a = Math.abs(off);
    t.keys = a < 25 ? 'W' : a < 65 ? (off > 0 ? 'W+A' : 'W+D') : a < 115 ? (off > 0 ? 'A' : 'D') : a < 155 ? (off > 0 ? 'S+A' : 'S+D') : 'S';
  }
  return true;
}

(async () => {
  const files = process.argv.slice(2);
  if (files.length === 0) {
    process.stderr.write('usage: node nade_throws.js <recording.dem> ...\n');
    process.exit(2);
  }
  for (const f of files) await readDemo(f);
})();
