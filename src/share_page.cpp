// The public web page for one match. What other files may use from here is
// listed in share_page.hpp.

#include "csgo_project/share_page.hpp"

#include "csgo_project/json.hpp"
#include "csgo_project/web_brand.hpp"

#include <cctype>
#include <ctime>
#include <sstream>

namespace cs {
namespace {

std::string html_escape(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out.push_back(c);
        }
    }
    return out;
}

// "de_mirage" -> "Mirage", "de_dust2" -> "Dust2".
std::string map_label(const std::string& engineName)
{
    std::string name = engineName;
    for (const char* prefix : {"de_", "cs_", "ar_", "dz_"}) {
        if (name.rfind(prefix, 0) == 0) {
            name = name.substr(3);
            break;
        }
    }
    bool start = true;
    for (char& c : name) {
        if (c == '_') {
            c = ' ';
            start = true;
        } else if (start) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            start = false;
        }
    }
    return name.empty() ? std::string("Unknown map") : name;
}

const char* const kPageTop = R"PAGE(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="color-scheme" content="dark">
)PAGE";

// The page's look: the launcher's own colours and fonts (see
// ui/src/styles/tokens.css), so a shared match looks like CS:GO Project.
// Split in three because MSVC refuses one string literal over about 16,000
// characters.
const char* const kPageStyle = R"PAGE(<style>
  :root { --bg:#0b0e13; --bg2:#11161e; --surface:#141a23; --raised:#1a212c; --hover:#1f2733; --border:#232b36; --divider:#1c232d;
          --accent:#4e82ff; --accent-hover:#6394ff; --accent-wash:#18243c; --accent-border:#2f4c8c; --accent-soft:#9dbaff;
          --text:#f2f5f9; --text2:#a3aebf; --muted:#6d7889; --overline:#74809a; --bad:#e34b57;
          --font-ui:'Fraunces Soft','Segoe UI Variable','Segoe UI',system-ui,sans-serif;
          --font-display:'Fraunces Soft','Segoe UI Variable','Segoe UI',system-ui,sans-serif; }
  * { box-sizing:border-box; }
  body { margin:0; background:var(--bg); color:var(--text); font:500 15px/1.45 var(--font-ui); -webkit-font-smoothing:antialiased;
         background-image:radial-gradient(900px 420px at 15% -10%, rgba(78,130,255,.14), transparent 70%); background-repeat:no-repeat; }
  main { max-width:960px; margin:0 auto; padding:24px 20px 48px; }
  .top { display:flex; align-items:center; justify-content:space-between; gap:12px; flex-wrap:wrap; }
  .brand { display:flex; align-items:center; gap:10px; color:inherit; text-decoration:none; }
  .brand__mark { width:40px; height:40px; background:var(--cs-logo) center / contain no-repeat; flex:none; }
  .brand__word { display:flex; flex-direction:column; font:900 17px/1 var(--font-display); }
  .brand__word b { font-weight:900; }
  .brand__word b + b { color:var(--accent); }
  .site { color:var(--text2); font-size:13px; text-decoration:none; border:1px solid var(--border); background:var(--surface); border-radius:999px; padding:7px 12px; }
  .site:hover { color:var(--text); border-color:var(--accent-border); }
  .hero { margin-top:22px; background:var(--surface); border:1px solid var(--border); border-radius:14px; padding:22px 24px; box-shadow:0 1px 2px rgba(0,0,0,.4),0 8px 24px rgba(0,0,0,.28);
          display:grid; grid-template-columns:1fr auto; gap:8px 24px; align-items:center; }
  .eyebrow { font:800 11px/1.3 var(--font-ui); letter-spacing:.12em; text-transform:uppercase; color:var(--overline); margin:0 0 4px; }
  h1 { font:700 34px/1.1 var(--font-display); margin:0; }
  .when { color:var(--text2); font-size:13px; margin-top:6px; }
  .score { font:800 64px/1 var(--font-ui); font-variant-numeric:tabular-nums; letter-spacing:-.02em; white-space:nowrap; color:var(--muted); }
  .score .win { color:var(--accent); }
  .score .sep { color:var(--border); margin:0 8px; }
  .facts { grid-column:1 / -1; display:flex; flex-wrap:wrap; gap:8px; margin-top:10px; }
  .chip { font:700 12px/1 var(--font-ui); padding:8px 12px; border-radius:999px; background:var(--bg2); border:1px solid var(--border); color:var(--text2); }
  .chip b { color:var(--text); font-weight:800; }
  .chip--accent { background:var(--accent-wash); border-color:var(--accent-border); color:var(--accent-soft); }
  .chip--accent b { color:#fff; }
  section { background:var(--surface); border:1px solid var(--border); border-radius:14px; margin-top:16px; overflow:hidden; }
  section.won { border-color:var(--accent-border); }
  .board-head { display:flex; justify-content:space-between; align-items:baseline; gap:12px; padding:14px 18px; border-bottom:1px solid var(--divider); }
  .board-head h2 { font:700 19px/1.2 var(--font-display); margin:0; }
  section.won .board-head { background:linear-gradient(90deg, var(--accent-wash), transparent); }
  section.won .board-head h2 { color:#fff; }
  .board-head span { color:var(--text2); font-size:13px; white-space:nowrap; }
  .scroll { overflow-x:auto; }
  table { width:100%; border-collapse:collapse; font-size:14px; }
  th { font:800 11px/1.3 var(--font-ui); letter-spacing:.08em; text-transform:uppercase; color:var(--overline); text-align:left; padding:10px 18px; white-space:nowrap; }
  td { padding:10px 18px; border-top:1px solid var(--divider); white-space:nowrap; }
  th.n, td.n { text-align:right; font-variant-numeric:tabular-nums; padding-left:8px; }
  th:first-child, td:first-child { width:100%; }
  tbody tr:hover td { background:var(--hover); }
  td.name { font-weight:700; max-width:280px; overflow:hidden; text-overflow:ellipsis; }
  .top1 { display:inline-block; width:8px; height:8px; border-radius:50%; background:var(--accent); margin-right:8px; vertical-align:middle; }
  .left td { color:var(--muted); }
  .left td.name { font-weight:500; }
  .low { color:var(--muted); }
  .actions { display:flex; flex-wrap:wrap; gap:10px; margin-top:22px; }
  button { font:700 13px/1 var(--font-ui); border-radius:10px; padding:12px 18px; cursor:pointer; border:1px solid var(--border); background:var(--raised); color:var(--text); }
  button:hover { background:var(--hover); }
  button.primary { background:var(--accent); border-color:var(--accent); color:#fff; }
  button.primary:hover { background:var(--accent-hover); }
  button:disabled { opacity:.6; cursor:default; }
  .note { color:var(--muted); font-size:13px; margin-top:28px; }
  .missing { margin-top:22px; background:var(--surface); border:1px solid var(--border); border-radius:14px; padding:24px; }
  @media (max-width:640px) {
    main { padding:16px 14px 36px; }
    .hero { grid-template-columns:1fr; padding:18px; }
    h1 { font-size:28px; }
    .score { font-size:52px; }
    th, td { padding:9px 10px; }
    th.n, td.n { padding-left:6px; }
    td.name { max-width:150px; }
    .board-head { padding:12px 14px; }
    .hide-small { display:none; }
    button { flex:1 1 auto; }
  }
</style>
</head>
<body>
<main id="main"></main>
)PAGE";

const char* const kPageScript = R"PAGE(<script>
(function () {
  var M = window.MATCH;
  var main = document.getElementById('main');
  function el(tag, attrs, children) {
    var n = document.createElement(tag);
    for (var k in (attrs || {})) n.setAttribute(k, attrs[k]);
    (children || []).forEach(function (c) { if (c !== null && c !== undefined) n.appendChild(typeof c === 'string' ? document.createTextNode(c) : c); });
    return n;
  }
  main.appendChild(el('div', { 'class': 'top' }, [
    el('span', { 'class': 'brand' }, [el('span', { 'class': 'brand__mark', 'aria-hidden': 'true' }), el('span', { 'class': 'brand__word' }, [el('b', {}, ['CS:GO']), el('b', {}, ['PROJECT'])])]),
    el('a', { 'class': 'site', href: 'https://example.com' }, ['example.com'])
  ]));
  if (!M || !M.sides) {
    main.appendChild(el('div', { 'class': 'missing' }, [el('h1', {}, ['That match is not on record.']), el('p', { 'class': 'when' }, ['The link may be mistyped, or the match was removed.'])]));
    return;
  }
  var a = M.sides[0] || { roundsWon: 0, roundsLost: 0, players: [] };
  var b = M.sides[1] || { roundsWon: 0, players: [] };
  var scoreB = M.sidesKnown ? b.roundsWon : a.roundsLost;
  var when = M.timestamp ? new Date(M.timestamp * 1000).toLocaleString('en-GB', { weekday: 'short', day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit', timeZone: 'Europe/London' }) + ' UK time' : '';
  var everyone = a.players.concat(M.sidesKnown ? b.players : []);
  var best = everyone.slice().sort(function (x, y) { return y.kills - x.kills || x.deaths - y.deaths; })[0];
  var bestAdr = everyone.filter(function (p) { return p.rounds > 0; }).sort(function (x, y) { return y.damage / y.rounds - x.damage / x.rounds; })[0];
  var rounds = a.roundsWon + scoreB;
  var hsKnown = everyone.some(function (p) { return p.headshots > 0; });

  var facts = el('div', { 'class': 'facts' });
  if (best) facts.appendChild(el('span', { 'class': 'chip chip--accent' }, ['Top fragger ', el('b', {}, [best.name]), ' · ' + best.kills + ' kills']));
  if (bestAdr) facts.appendChild(el('span', { 'class': 'chip' }, ['Most damage ', el('b', {}, [bestAdr.name]), ' · ' + Math.round(bestAdr.damage / bestAdr.rounds) + ' ADR']));
  if (rounds > 0) facts.appendChild(el('span', { 'class': 'chip' }, [el('b', {}, [String(rounds)]), ' rounds']));
  main.appendChild(el('div', { 'class': 'hero' }, [
    el('div', {}, [el('p', { 'class': 'eyebrow' }, ['Match result']), el('h1', {}, [M.mapLabel]), el('div', { 'class': 'when' }, [when])]),
    el('div', { 'class': 'score', 'aria-label': 'Score ' + a.roundsWon + ' to ' + scoreB }, [
      el('span', a.won ? { 'class': 'win' } : {}, [String(a.roundsWon)]), el('span', { 'class': 'sep' }, [':']),
      el('span', b.won ? { 'class': 'win' } : {}, [String(scoreB)])
    ]),
    facts
  ]));

  function board(side, title) {
    var s = el('section', side.won ? { 'class': 'won' } : {}, [
      el('div', { 'class': 'board-head' }, [el('h2', {}, [title]), el('span', {}, [M.sidesKnown ? side.roundsWon + ' rounds won' : ''])])
    ]);
    var t = el('table');
    var cols = [['Player', ''], ['K', 'n'], ['D', 'n'], ['K/D', 'n'], ['HS%', 'n hide-small'], ['ADR', 'n']];
    t.appendChild(el('thead', {}, [el('tr', {}, cols.map(function (c) { return el('th', c[1] ? { 'class': c[1] } : {}, [c[0]]); }))]));
    var body = el('tbody');
    side.players.slice().sort(function (x, y) { return y.kills - x.kills || x.deaths - y.deaths; }).forEach(function (p) {
      var ratio = p.deaths > 0 ? p.kills / p.deaths : p.kills;
      var kd = p.deaths > 0 ? ratio.toFixed(2) : String(p.kills);
      var hs = hsKnown && p.kills > 0 ? Math.round(100 * p.headshots / p.kills) + '%' : '–';
      var adr = p.rounds > 0 ? String(Math.round(p.damage / p.rounds)) : '–';
      var name = el('td', { 'class': 'name', title: p.name }, [p === best ? el('span', { 'class': 'top1', title: 'Top fragger' }) : null, p.name + (p.disconnected ? ' (left early)' : '')]);
      body.appendChild(el('tr', p.disconnected ? { 'class': 'left' } : {}, [
        name,
        el('td', { 'class': 'n' }, [String(p.kills)]), el('td', { 'class': 'n' }, [String(p.deaths)]),
        el('td', { 'class': 'n' + (ratio < 1 ? ' low' : '') }, [kd]), el('td', { 'class': 'n hide-small' }, [hs]), el('td', { 'class': 'n' }, [adr])
      ]));
    });
    t.appendChild(body);
    s.appendChild(el('div', { 'class': 'scroll' }, [t]));
    main.appendChild(s);
  }
  if (M.sidesKnown) {
    board(a, a.won ? 'Winners' : 'Team one');
    board(b, b.won ? 'Winners' : 'Team two');
  } else {
    board(a, 'Everyone (a tied map)');
  }
)PAGE";

const char* const kPageScriptEnd = R"PAGE(
  // The picture for posting: 1200 x 630, the size link previews use. Drawn
  // after the page's fonts have loaded, so it uses the same letters.
  function loadImage(src) {
    return new Promise(function (resolve) { var i = new Image(); i.onload = function () { resolve(i); }; i.onerror = function () { resolve(null); }; i.src = src; });
  }
  function logoSource() {
    var v = getComputedStyle(document.documentElement).getPropertyValue('--cs-logo').trim();
    var m = /^url\(["']?(.*?)["']?\)$/.exec(v);
    return m ? m[1] : '';
  }
  var UI = "'Fraunces Soft', 'Segoe UI', sans-serif", DISPLAY = "'Fraunces Soft', 'Segoe UI', sans-serif";
  function picture() {
    var fonts = document.fonts ? Promise.all([
      document.fonts.load('900 40px ' + DISPLAY), document.fonts.load('800 40px ' + UI), document.fonts.load('700 20px ' + UI), document.fonts.load('500 20px ' + UI)
    ]).catch(function () {}) : Promise.resolve();
    return Promise.all([fonts, loadImage(logoSource())]).then(function (got) {
      var logo = got[1];
      var c = document.createElement('canvas');
      c.width = 1200; c.height = 630;
      var g = c.getContext('2d');
      g.fillStyle = '#0b0e13'; g.fillRect(0, 0, 1200, 630);
      var glow = g.createRadialGradient(220, -40, 10, 220, -40, 720);
      glow.addColorStop(0, 'rgba(78,130,255,0.30)'); glow.addColorStop(1, 'rgba(78,130,255,0)');
      g.fillStyle = glow; g.fillRect(0, 0, 1200, 630);
      g.fillStyle = '#4e82ff'; g.fillRect(0, 0, 1200, 6);
      function text(t, x, y, font, color, align) { g.font = font; g.fillStyle = color; g.textAlign = align || 'left'; g.fillText(t, x, y); return g.measureText(t).width; }
      function fit(t, font, max) { g.font = font; if (g.measureText(t).width <= max) return t; while (t.length > 1 && g.measureText(t + '…').width > max) t = t.slice(0, -1); return t + '…'; }
      // Brand
      if (logo) g.drawImage(logo, 60, 44, 60, 60);
      text('CS:GO', logo ? 132 : 60, 72, '900 26px ' + DISPLAY, '#f2f5f9');
      text('PROJECT', logo ? 132 : 60, 100, '900 26px ' + DISPLAY, '#4e82ff');
      text(when, 1140, 80, '500 20px ' + UI, '#a3aebf', 'right');
      // Map and score
      text('MATCH RESULT', 60, 176, '800 16px ' + UI, '#74809a');
      text(fit(M.mapLabel, '700 52px ' + DISPLAY, 560), 60, 230, '700 52px ' + DISPLAY, '#f2f5f9');
      g.font = '800 128px ' + UI;
      var left = String(a.roundsWon), right = String(scoreB);
      var wr = g.measureText(right).width, wsep = g.measureText(':').width;
      text(right, 1140, 256, '800 128px ' + UI, b.won ? '#4e82ff' : '#6d7889', 'right');
      text(':', 1140 - wr - 20, 248, '800 128px ' + UI, '#232b36', 'right');
      text(left, 1140 - wr - wsep - 40, 256, '800 128px ' + UI, a.won ? '#4e82ff' : '#6d7889', 'right');
      // Two short scoreboards
      function column(side, x, title) {
        g.fillStyle = '#141a23'; g.strokeStyle = side.won ? '#2f4c8c' : '#232b36'; g.lineWidth = 2;
        if (g.roundRect) { g.beginPath(); g.roundRect(x, 296, 520, 290, 14); g.fill(); g.stroke(); } else { g.fillRect(x, 296, 520, 290); }
        text(title.toUpperCase(), x + 24, 332, '800 15px ' + UI, side.won ? '#9dbaff' : '#74809a');
        text('K / D', x + 400, 332, '800 15px ' + UI, '#74809a', 'right');
        text('ADR', x + 496, 332, '800 15px ' + UI, '#74809a', 'right');
        side.players.slice().sort(function (p, q) { return q.kills - p.kills || p.deaths - q.deaths; }).slice(0, 5).forEach(function (p, i) {
          var y = 376 + i * 44;
          if (p === best) { g.fillStyle = '#4e82ff'; g.beginPath(); g.arc(x + 28, y - 8, 5, 0, Math.PI * 2); g.fill(); }
          text(fit(p.name, '700 24px ' + UI, 236), x + 44, y, '700 24px ' + UI, p.disconnected ? '#6d7889' : '#f2f5f9');
          text(p.kills + ' / ' + p.deaths, x + 400, y, '700 24px ' + UI, '#a3aebf', 'right');
          text(p.rounds > 0 ? String(Math.round(p.damage / p.rounds)) : '–', x + 496, y, '700 24px ' + UI, '#a3aebf', 'right');
        });
      }
      if (M.sidesKnown) { column(a, 60, a.won ? 'Winners' : 'Team one'); column(b, 620, b.won ? 'Winners' : 'Team two'); }
      else { column(a, 60, 'Everyone'); }
      text('example.com', 1140, 612, '500 18px ' + UI, '#6d7889', 'right');
      return c;
    });
  }
  var save = el('button', { type: 'button', 'class': 'primary' }, ['Save picture']);
  save.addEventListener('click', function () {
    save.disabled = true;
    picture().then(function (c) {
      var link = document.createElement('a');
      link.download = 'csgo-project-' + (M.map || 'match') + '.png';
      link.href = c.toDataURL('image/png');
      document.body.appendChild(link); link.click(); link.remove();
    }).then(function () { save.disabled = false; }, function () { save.disabled = false; });
  });
  var copy = el('button', { type: 'button' }, ['Copy link']);
  copy.addEventListener('click', function () {
    var done = function () { copy.textContent = 'Link copied'; setTimeout(function () { copy.textContent = 'Copy link'; }, 2000); };
    if (navigator.clipboard) navigator.clipboard.writeText(location.href).then(done, function () {});
  });
  main.appendChild(el('div', { 'class': 'actions' }, [save, copy]));
  main.appendChild(el('p', { 'class': 'note' }, ['CS:GO Project is a community-run CS:GO project.']));
})();
</script>
</body>
</html>
)PAGE";

}  // namespace

// Makes the page of a shared match.
std::string build_match_share_page(const std::string& matchJson)
{
    std::string parseError;
    const json::Value match = json::parse(matchJson, parseError);
    const bool known = match.is_object() && match["ok"].as_bool(false) && match["sides"].is_array();

    // The page's data: names and the scoreboard only.
    json::Value data = json::Value::object();
    std::string title = "CS:GO Project match";
    std::string description = "That match is not on record.";
    if (known) {
        const std::string label = map_label(match["map"].as_string());
        data.set("map", match["map"].as_string());
        data.set("mapLabel", label);
        data.set("timestamp", match["timestamp"].as_integer(0));
        data.set("sidesKnown", match["sidesKnown"].as_bool(false));
        json::Value sides = json::Value::array();
        std::string topName;
        long long topKills = -1;
        for (const json::Value& side : match["sides"].items()) {
            json::Value s = json::Value::object();
            s.set("roundsWon", side["roundsWon"].as_integer(0));
            s.set("roundsLost", side["roundsLost"].as_integer(0));
            s.set("won", side["won"].as_bool(false));
            json::Value players = json::Value::array();
            for (const json::Value& player : side["players"].items()) {
                json::Value p = json::Value::object();
                p.set("name", player["name"].as_string());
                p.set("kills", player["kills"].as_integer(0));
                p.set("deaths", player["deaths"].as_integer(0));
                p.set("headshots", player["headshots"].as_integer(0));
                p.set("damage", player["damage"].as_integer(0));
                p.set("rounds", player["rounds"].as_integer(0));
                p.set("disconnected", player["disconnected"].as_bool(false));
                if (player["kills"].as_integer(0) > topKills) {
                    topKills = player["kills"].as_integer(0);
                    topName = player["name"].as_string();
                }
                players.push_back(p);
            }
            s.set("players", players);
            sides.push_back(s);
        }
        data.set("sides", sides);
        const json::Value& a = match["sides"][std::size_t{0}];
        const json::Value& b = match["sides"][std::size_t{1}];
        const long long scoreA = a["roundsWon"].as_integer(0);
        const long long scoreB = match["sidesKnown"].as_bool(false) ? b["roundsWon"].as_integer(0) : a["roundsLost"].as_integer(0);
        title = label + " " + std::to_string(scoreA) + " : " + std::to_string(scoreB) + " | CS:GO Project";
        description = "A CS:GO Project match on " + label + ", " + std::to_string(scoreA) + " to " +
                      std::to_string(scoreB) + ".";
        if (topKills >= 0 && !topName.empty()) {
            description += " Top fragger: " + topName + " with " + std::to_string(topKills) + " kills.";
        }
    }

    // Inside <script>: a "<" anywhere could close the tag, so every one is
    // written as <, which JSON reads back as the same character.
    std::string dataText = known ? data.serialize() : std::string("null");
    std::string safeData;
    safeData.reserve(dataText.size());
    for (const char c : dataText) {
        if (c == '<') {
            safeData += "\\u003c";
        } else {
            safeData.push_back(c);
        }
    }

    std::ostringstream page;
    page << kPageTop
         << "<title>" << html_escape(title) << "</title>\n"
         << "<meta name=\"description\" content=\"" << html_escape(description) << "\">\n"
         << "<meta property=\"og:site_name\" content=\"CSGO Project\">\n"
         << "<meta property=\"og:type\" content=\"website\">\n"
         << "<meta property=\"og:title\" content=\"" << html_escape(title) << "\">\n"
         << "<meta property=\"og:description\" content=\"" << html_escape(description) << "\">\n"
         << "<meta name=\"theme-color\" content=\"#4e82ff\">\n"
         << web_brand_head()
         << "<script>window.MATCH = " << safeData << ";</script>\n"
         << kPageStyle << kPageScript << kPageScriptEnd;
    return page.str();
}

}  // namespace cs
