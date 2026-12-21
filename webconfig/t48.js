// SPDX-License-Identifier: AGPL-3.0-or-later
// The web setup page works without this, but for an app's page. It adds two comforts: the
// number beside a slider follows it, and Delete and Remove ask first; and it carries an
// app's page's files (below).
document.querySelectorAll('input[type=range]').forEach(function (i) {
  var o = i.parentNode.querySelector('output');
  if (o) i.addEventListener('input', function () { o.textContent = i.value; });
});
document.querySelectorAll('[data-ask]').forEach(function (b) {
  b.addEventListener('click', function (e) { if (!confirm(b.getAttribute('data-ask'))) e.preventDefault(); });
});
// An app's page (/apps/web, docs/web.md#an-apps-page): the frame is sandboxed, a site of its
// own, so it asks here for the files its manifest offers and this page fetches them, paired.
(function () {
  var frame = document.getElementById('appweb');
  if (!frame) return;
  var id = frame.getAttribute('data-id');
  var token = document.querySelector('#appweb-form input[name=csrf]').value;
  var status = document.getElementById('appweb-status');
  var files = {};
  document.querySelectorAll('#appweb-files li').forEach(function (li) {
    files[li.getAttribute('data-name')] = { name: li.getAttribute('data-name'), label: li.getAttribute('data-label'),
      max: Number(li.getAttribute('data-max')) };
  });
  function list() { return Object.keys(files).map(function (k) { return files[k]; }); }
  function answer(to, m) { m.seq = to.seq; m.t48 = to.t48; frame.contentWindow.postMessage(m, '*'); }
  function said(text, bad) { status.textContent = text; status.classList.toggle('bad', !!bad); }
  function file(name) { return '/apps/file?api=1&id=' + encodeURIComponent(id) + '&name=' + encodeURIComponent(name); }
  window.addEventListener('message', function (ev) {
    var d = ev.data;
    if (ev.source !== frame.contentWindow || !d || typeof d !== 'object' || typeof d.t48 !== 'string') return;
    var f = typeof d.name === 'string' && Object.prototype.hasOwnProperty.call(files, d.name) ? files[d.name] : null;
    if (d.t48 === 'hello') return answer(d, { ok: true, id: id, files: list(), theme: document.documentElement.getAttribute('data-theme') });
    if (d.t48 !== 'read' && d.t48 !== 'write') return answer(d, { ok: false, error: 'Not something this page does' });
    if (!f) return answer(d, { ok: false, error: 'Not a file the app offers' });
    if (d.t48 === 'read') {
      fetch(file(f.name), { credentials: 'same-origin', cache: 'no-store' }).then(function (res) {
        return res.text().then(function (text) {
          if (res.ok) answer(d, { ok: true, text: text });
          else answer(d, { ok: false, missing: res.status === 404, error: text });
        });
      }).catch(function () { answer(d, { ok: false, error: 'The phone did not answer' }); });
      return;
    }
    if (typeof d.text !== 'string') return answer(d, { ok: false, error: 'Only text can be saved' });
    var blob = new Blob([d.text], { type: 'application/octet-stream' });
    if (blob.size > f.max) return answer(d, { ok: false, error: f.label + ' may be ' + Math.ceil(f.max / 1024) + ' KB at most' });
    var form = new FormData();
    form.append('csrf', token);
    form.append('id', id);
    form.append('name', f.name);
    form.append('file', blob, f.name);
    fetch('/apps/file?api=1', { method: 'POST', body: form, credentials: 'same-origin' }).then(function (res) {
      return res.text().then(function (text) {
        var ok = res.ok && !res.redirected;
        said(ok ? f.label + ' saved to the phone, ' + new Date().toLocaleTimeString() + '.' : f.label + ' not saved: ' + text, !ok);
        answer(d, ok ? { ok: true } : { ok: false, error: text });
      });
    }).catch(function () {
      said(f.label + ' not saved: the phone did not answer.', true);
      answer(d, { ok: false, error: 'The phone did not answer' });
    });
  });
})();
