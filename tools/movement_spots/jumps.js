// CS:GO Project: every jump pros made in a live round, for the Movement
// warm-up mode's jump spots (1 Dec 2026).
//
// For each jump it writes one JSON line: the path the player took for the
// two seconds before taking off, where they took off, the path through the
// air, where they landed, whether they crouched in the air, how fast they
// were going, and the half second after landing. make_spots.py then keeps
// the jumps that pros made again and again at the same place and turns them
// into the Movement mode's spots.
//
//   npm install demofile@2   (once, in this folder or tools/nade_lineups)
//   node jumps.js <recording.dem> [more.dem ...] >> jumps.jsonl
'use strict';
const fs = require('fs');
const path = require('path');
const { DemoFile } = require('demofile');

const r1 = (v) => Math.round(v * 10) / 10;
const pt = (p) => [r1(p.x), r1(p.y), r1(p.z)];

function flagsOf(pl) {
  try { return pl.getProp('DT_BasePlayer', 'm_fFlags'); } catch (e) { return 1; }
}

// Reads the jumps out of a recording.
function readDemo(file) {
  return new Promise((resolve) => {
    const demo = new DemoFile();
    let live = false;
    let count = 0;
    const trail = new Map(); // player index -> [[x, y, z, t, ground], ...] (last 2.5 s)
    const air = new Map();   // player index -> the jump being followed

    demo.gameEvents.on('round_freeze_end', () => { live = true; });
    demo.gameEvents.on('round_end', () => { live = false; air.clear(); });

    demo.on('tickend', (tick) => {
      const t = tick * demo.tickInterval;
      for (const pl of demo.players) {
        if (!pl || !pl.isAlive || (pl.teamNumber !== 2 && pl.teamNumber !== 3)) continue;
        const p = pl.position;
        const f = flagsOf(pl);
        const ground = (f & 1) !== 0;
        const duck = (f & 2) !== 0;
        let list = trail.get(pl.index);
        if (!list) { list = []; trail.set(pl.index, list); }
        const prev = list[list.length - 1];
        list.push([p.x, p.y, p.z, t, ground]);
        while (list.length > 0 && t - list[0][3] > 2.5) list.shift();

        const j = air.get(pl.index);
        if (j) {
          j.air.push(pt(p));
          if (duck) j.duck = true;
          if (p.z - j.take[2] > j.up) j.up = p.z - j.take[2];
          if (ground && !j.landed) {
            j.landed = true;
            j.land = pt(p);
            j.airTime = r1(t - j.t0);
            j.after = [];
            j.landAt = t;
          } else if (j.landed) {
            j.after.push(pt(p));
            if (t - j.landAt > 0.6) {
              air.delete(pl.index);
              process.stdout.write(JSON.stringify(j.out()) + '\n');
              count++;
            }
          } else if (t - j.t0 > 3.0) {
            air.delete(pl.index); // fell a long way, or died in the air
          }
          continue;
        }
        if (!live || !prev || !prev[4] || ground) continue;
        // Left the ground this tick. A jump goes up fast; walking off a
        // ledge does not.
        const vz = pl.velocity ? pl.velocity.z : 0;
        if (vz < 150) continue;
        const before = [];
        for (let i = 0; i < list.length - 1; i += 4) before.push(pt({ x: list[i][0], y: list[i][1], z: list[i][2] }));
        const v = pl.velocity;
        const jump = {
          t0: t, take: pt(p), air: [], duck, up: 0, landed: false, land: null, after: null, landAt: 0, airTime: 0,
          out() {
            const dx = this.land[0] - this.take[0], dy = this.land[1] - this.take[1];
            return {
              map: demo.header.mapName,
              demo: path.basename(file),
              side: pl.teamNumber === 2 ? 't' : 'ct',
              before, take: this.take, air: this.air.filter((_, i) => i % 2 === 0), land: this.land,
              after: this.after.filter((_, i) => i % 4 === 0),
              duck: this.duck, up: r1(this.up), dz: r1(this.land[2] - this.take[2]),
              dist: r1(Math.hypot(dx, dy)), speed: r1(Math.hypot(v.x, v.y)), airTime: this.airTime,
              yaw: r1(pl.eyeAngles ? pl.eyeAngles.yaw : 0),
            };
          },
        };
        air.set(pl.index, jump);
      }
    });

    demo.on('end', (e) => {
      process.stderr.write(`${path.basename(file)}: ${count} jumps${e && e.error ? ' (stopped: ' + e.error + ')' : ''}\n`);
      resolve();
    });
    demo.parseStream(fs.createReadStream(file));
  });
}

(async () => {
  for (const f of process.argv.slice(2)) await readDemo(f);
})();
