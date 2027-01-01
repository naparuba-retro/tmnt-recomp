'use strict';
// Editor of the tables of shapes of the 3D view: a table per level, 16 letters per 32x32 cell of the map (one per 8x8 square).

const SHAPES = [
  ['.', 'sol', null], ['W', 'eau', '#00d8ff'], ['H', 'trou', '#202020'], ['R', 'toit', '#ff3030'],
  ['F', 'façade', '#ff9a00'], ['T', 'arbre, haie', '#ff30ff'], ['L', 'muret, barrière', '#ffe000'], ['B', 'bloc', '#a05030'],
  ['C', 'paroi qui descend', '#00c060'],
];
const COLOURS = Object.fromEntries(SHAPES.map(([letter, , colour]) => [letter, colour]));
const $ = id => document.getElementById(id);

let levels = [];
const tables = {}, pictures = {}, dirty = new Set(), history = [];
let level = null, selected = null, brush = 'R', painting = false;

const image = src => new Promise((resolve, reject) => {
  const img = new Image();
  img.onload = () => resolve(img);
  img.onerror = () => reject(new Error(src));
  img.src = src;
});
const table = () => tables[level.level];
const shapesOf = cell => table().cells[cell] || '.'.repeat(16);
const hex = cell => cell.toString(16).toUpperCase().padStart(2, '0');

function status(text) {
  $('status').textContent = text || (dirty.size ? `Non enregistré : niveau ${[...dirty].sort().join(', ')}` : '');
}

function drawShapes(ctx, shapes, x, y, square, letters) {
  for (let q = 0; q < 16; q++) {
    const colour = COLOURS[shapes[q]];
    if (!colour) continue;
    const qx = x + (q % 4) * square, qy = y + Math.floor(q / 4) * square;
    ctx.globalAlpha = 0.4;
    ctx.fillStyle = colour;
    ctx.fillRect(qx, qy, square, square);
    ctx.globalAlpha = 1;
    if (letters) {
      ctx.fillStyle = '#000';
      ctx.fillText(shapes[q], qx + square / 2 + 1, qy + square / 2 + 1);
      ctx.fillStyle = colour === '#202020' ? '#fff' : colour;
      ctx.fillText(shapes[q], qx + square / 2, qy + square / 2);
    }
  }
}

function drawMap() {
  const zoom = Number($('zoom').value), size = 32 * zoom, canvas = $('map');
  canvas.width = level.w * size;
  canvas.height = level.h * size;
  const ctx = canvas.getContext('2d');
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(pictures[level.level].map, 0, 0, canvas.width, canvas.height);
  for (let cy = 0; cy < level.h; cy++) {
    for (let cx = 0; cx < level.w; cx++) {
      const cell = level.map[cy][cx], x = cx * size, y = cy * size;
      if ($('showShapes').checked) drawShapes(ctx, shapesOf(cell), x, y, size / 4, false);
      if ($('showWalls').checked) {
        level.collision[level.cells.indexOf(cell)].forEach((type, q) => {
          if (!type) return;
          ctx.strokeStyle = type === 4 ? '#ff2020' : type === 12 ? '#20e0ff' : '#ffffff';
          ctx.strokeRect(x + (q % 2) * size / 2 + 2.5, y + Math.floor(q / 2) * size / 2 + 2.5, size / 2 - 5, size / 2 - 5);
        });
      }
      if (cell === selected) {
        ctx.strokeStyle = '#ffff00';
        ctx.lineWidth = 3;
        ctx.strokeRect(x + 1.5, y + 1.5, size - 3, size - 3);
        ctx.lineWidth = 1;
      }
    }
  }
}

function drawCell() {
  const canvas = $('cell'), ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, 320, 320);
  if (selected === null) {
    $('cellName').textContent = 'Cliquez sur la carte';
    return;
  }
  const index = level.cells.indexOf(selected);
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(pictures[level.level].cells, (index % 16) * 32, Math.floor(index / 16) * 32, 32, 32, 0, 0, 320, 320);
  ctx.font = 'bold 26px system-ui';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  drawShapes(ctx, shapesOf(selected), 0, 0, 80, true);
  ctx.strokeStyle = 'rgba(255,255,0,.6)';
  for (let k = 1; k < 4; k++) {
    ctx.beginPath();
    ctx.moveTo(k * 80 + 0.5, 0);
    ctx.lineTo(k * 80 + 0.5, 320);
    ctx.moveTo(0, k * 80 + 0.5);
    ctx.lineTo(320, k * 80 + 0.5);
    ctx.stroke();
  }
  const uses = level.map.flat().filter(c => c === selected).length;
  $('cellName').textContent = `Case ${hex(selected)} — ${uses} fois dans la carte`;
}

function select(cell, scroll) {
  selected = cell;
  document.querySelectorAll('#cellList canvas').forEach(c => c.classList.toggle('on', Number(c.dataset.cell) === cell));
  drawMap();
  drawCell();
  if (scroll) {
    const y = level.map.findIndex(row => row.includes(cell)), size = 32 * Number($('zoom').value);
    if (y >= 0) $('mapBox').scrollTo({left: level.map[y].indexOf(cell) * size - 100, top: y * size - 100});
  }
}

function paint(event, whole) {
  if (selected === null) return;
  const q = Math.min(3, Math.floor(event.offsetY / 80)) * 4 + Math.min(3, Math.floor(event.offsetX / 80));
  const before = shapesOf(selected);
  const after = whole ? brush.repeat(16) : before.slice(0, q) + brush + before.slice(q + 1);
  if (after === before) return;
  history.push({level: level.level, cell: selected, shapes: before});
  table().cells[selected] = after;
  dirty.add(level.level);
  drawCell();
  drawMap();
  status();
}

function undo() {
  const last = history.pop();
  if (!last) return;
  tables[last.level].cells[last.cell] = last.shapes;
  dirty.add(last.level);
  if (last.level !== level.level) showLevel(levels.find(l => l.level === last.level));
  select(last.cell, false);
  status();
}

async function save() {
  for (const n of [...dirty]) {
    const reply = await fetch(`/api/table/${n}`, {method: 'POST', body: JSON.stringify(tables[n])});
    if (!reply.ok) {
      status(`Niveau ${n} : enregistrement refusé`);
      return;
    }
    dirty.delete(n);
  }
  status('Enregistré. Dans le jeu : V deux fois pour relire les tables.');
}

function setBrush(letter) {
  brush = letter;
  document.querySelectorAll('#shapes button').forEach(b => b.classList.toggle('on', b.dataset.shape === letter));
}

function showLevel(next) {
  level = next;
  selected = null;
  document.querySelectorAll('#levels button').forEach(b => b.classList.toggle('on', Number(b.dataset.level) === level.level));
  $('scale').value = table().scale;
  $('max').value = table().max;
  const list = $('cellList');
  list.textContent = '';
  level.cells.forEach((cell, i) => {
    const thumb = document.createElement('canvas');
    thumb.width = thumb.height = 32;
    thumb.dataset.cell = cell;
    thumb.title = hex(cell);
    thumb.getContext('2d').drawImage(pictures[level.level].cells, (i % 16) * 32, Math.floor(i / 16) * 32, 32, 32, 0, 0, 32, 32);
    thumb.onclick = () => select(cell, true);
    list.appendChild(thumb);
  });
  drawMap();
  drawCell();
}

async function start() {
  levels = await (await fetch('/build/streets.json')).json();
  for (const l of levels) {
    tables[l.level] = await (await fetch(`/api/table/${l.level}`)).json();
    pictures[l.level] = {map: await image(`/build/map_${l.level}.png`), cells: await image(`/build/cells_${l.level}.png`)};
    const button = document.createElement('button');
    button.textContent = `Niveau ${l.level}`;
    button.dataset.level = l.level;
    button.onclick = () => showLevel(l);
    $('levels').appendChild(button);
  }
  SHAPES.forEach(([letter, name, colour], i) => {
    const button = document.createElement('button');
    button.dataset.shape = letter;
    button.innerHTML = `<i style="background:${colour || 'transparent'}"></i>${name} <small>(${i + 1})</small>`;
    button.onclick = () => setBrush(letter);
    $('shapes').appendChild(button);
  });
  setBrush(brush);
  showLevel(levels[0]);

  $('map').onclick = event => {
    const size = 32 * Number($('zoom').value);
    const row = level.map[Math.floor(event.offsetY / size)];
    const cell = row && row[Math.floor(event.offsetX / size)];
    if (cell !== undefined) select(cell, false);
  };
  $('cell').onmousedown = event => {
    if (selected === null) return;
    if (event.button === 2) {
      setBrush(shapesOf(selected)[Math.floor(event.offsetY / 80) * 4 + Math.floor(event.offsetX / 80)]);
    } else {
      painting = !event.shiftKey;
      paint(event, event.shiftKey);
    }
  };
  $('cell').onmousemove = event => { if (painting) paint(event, false); };
  $('cell').oncontextmenu = event => event.preventDefault();
  window.onmouseup = () => { painting = false; };
  $('zoom').onchange = drawMap;
  $('showShapes').onchange = drawMap;
  $('showWalls').onchange = drawMap;
  for (const id of ['scale', 'max']) {
    $(id).onchange = () => {
      table()[id] = Number($(id).value);
      dirty.add(level.level);
      status();
    };
  }
  $('save').onclick = save;
  $('undo').onclick = undo;
  window.onkeydown = event => {
    const key = event.key.toLowerCase();
    if ((event.ctrlKey || event.metaKey) && key === 's') { event.preventDefault(); save(); return; }
    if ((event.ctrlKey || event.metaKey) && key === 'z') { event.preventDefault(); undo(); return; }
    if (event.target.tagName === 'INPUT') return;
    const i = '123456789'.indexOf(event.key);
    if (i >= 0) setBrush(SHAPES[i][0]);
  };
  window.onbeforeunload = event => { if (dirty.size) event.preventDefault(); };
}

start().catch(error => status(`Erreur : ${error.message}`));
