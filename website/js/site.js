// The site works without this file. It adds the guide search and folds the contents on small screens.
(function () {
  'use strict';
  var root = document.currentScript.getAttribute('data-root') || '';
  var side = document.querySelector('.side > details');
  if (side && window.matchMedia('(max-width: 56rem)').matches) side.open = false;

  var input = document.querySelector('[data-search]');
  var list = input.parentNode.querySelector('.results');
  var index = null, picked = -1;

  function load() {
    if (index) return Promise.resolve(index);
    return fetch(root + 'guide/search.json').then(function (r) { return r.json(); })
      .then(function (d) { index = d; return d; });
  }
  function score(a, words) {
    var title = a.title.toLowerCase(), total = 0;
    var keys = (a.keywords || []).join(' ').toLowerCase();
    var heads = a.headings.map(function (h) { return h.t; }).join(' ').toLowerCase();
    var text = (a.summary + ' ' + a.text).toLowerCase();
    for (var i = 0; i < words.length; i++) {
      var w = words[i];
      var s = (title.indexOf(w) >= 0 ? 12 : 0) + (keys.indexOf(w) >= 0 ? 8 : 0) +
              (heads.indexOf(w) >= 0 ? 4 : 0) + (text.indexOf(w) >= 0 ? 1 : 0);
      if (!s) return 0;
      total += s;
    }
    return total;
  }
  function item(a, words) {
    var li = document.createElement('li'), link = document.createElement('a'), sub = document.createElement('span');
    var head = a.headings.filter(function (h) {
      return words.some(function (w) { return h.t.toLowerCase().indexOf(w) >= 0; });
    })[0];
    link.href = root + 'guide/' + a.id + '/' + (head ? '#' + head.a : '');
    link.textContent = a.title;
    sub.textContent = head ? head.t : a.summary;
    link.appendChild(sub);
    li.appendChild(link);
    return li;
  }
  function show() {
    var words = input.value.toLowerCase().split(/\s+/).filter(Boolean);
    picked = -1;
    if (!words.length) { list.hidden = true; return; }
    load().then(function (d) {
      var hits = d.map(function (a) { return [score(a, words), a]; })
        .filter(function (x) { return x[0] > 0; })
        .sort(function (x, y) { return y[0] - x[0]; }).slice(0, 10);
      list.textContent = '';
      hits.forEach(function (x) { list.appendChild(item(x[1], words)); });
      if (!hits.length) {
        var li = document.createElement('li'), p = document.createElement('p');
        p.textContent = 'No article has these words. Try fewer, or ask on Discord.';
        li.appendChild(p); list.appendChild(li);
      }
      list.hidden = false;
    });
  }
  input.addEventListener('input', show);
  input.addEventListener('focus', function () { if (input.value) show(); });
  input.addEventListener('keydown', function (e) {
    var items = list.querySelectorAll('li');
    if (e.key === 'Escape') { list.hidden = true; return; }
    if (e.key === 'Enter') {
      var a = list.querySelector(picked >= 0 ? '.on a' : 'a');
      if (a && !list.hidden) { e.preventDefault(); location.href = a.href; }
      return;
    }
    if ((e.key !== 'ArrowDown' && e.key !== 'ArrowUp') || !items.length) return;
    e.preventDefault();
    picked = (picked + (e.key === 'ArrowDown' ? 1 : items.length - 1 + (picked < 0 ? 1 : 0))) % items.length;
    items.forEach(function (li, i) { li.classList.toggle('on', i === picked); });
    items[picked].scrollIntoView({ block: 'nearest' });
  });
  document.addEventListener('click', function (e) { if (!input.parentNode.contains(e.target)) list.hidden = true; });
  document.addEventListener('keydown', function (e) {
    if (e.key === '/' && !/INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName)) { e.preventDefault(); input.focus(); }
  });
})();
