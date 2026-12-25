// Zederia's website: the tour of the pages, the client tabs, copy buttons, the preview, the latest
// release and the repository's numbers from GitHub's API, and the count of visits. Every page works
// without it: the HTML already holds release 1.1.4, and everything the script folds away is shown.
(() => {
  'use strict';
  const repo = 'LesToqz/zederia';
  const api = `https://api.github.com/repos/${repo}`;
  const calm = matchMedia('(prefers-reduced-motion: reduce)');
  const oneColumn = matchMedia('(max-width: 999px)');
  const show = (el, on) => el.toggleAttribute('data-closed', !on);

  // --- The tour: one page open at a time, chosen in the list or on the picture's own page tabs -------
  document.querySelectorAll('[data-tour]').forEach((tour) => {
    const rows = [...tour.querySelectorAll('.row')];
    const parts = (row) => row.getAttribute('aria-controls').split(' ').map((id) => document.getElementById(id));
    const mark = (row, on) => {
      row.setAttribute('aria-expanded', String(on));
      row.toggleAttribute('aria-disabled', false);
      if (on) row.setAttribute('aria-disabled', 'true'); // the open page stays open
      parts(row).forEach((el) => show(el, on));
    };
    // The page that closes above moves everything below it. In one column the row that was pressed (or
    // the picture whose tab was) stays where it was; beside the picture the window only follows a row
    // that would leave it.
    const open = (row, frame) => {
      const top = (el) => el.getBoundingClientRect().top;
      const before = top(frame || row);
      rows.forEach((r) => mark(r, r === row));
      const now = top(frame ? parts(row)[1].querySelector('.shot-frame') : row);
      if (Math.abs(now - before) > 1 && (frame || oneColumn.matches || now < 90)) scrollBy({ top: now - before, behavior: 'instant' });
    };
    rows.forEach((row) => {
      row.addEventListener('click', () => { if (row.getAttribute('aria-expanded') !== 'true') open(row); });
      row.addEventListener('pointerenter', () => { // fetch the picture a moment before it is asked for
        const img = parts(row)[1].querySelector('img');
        if (img) img.loading = 'eager';
      });
    });
    mark(rows[0], true);

    // Where the page tabs are in a 1320-pixel picture.
    const tabs = [[162, 256], [256, 315], [316, 395], [396, 481], [483, 561], [562, 667], [668, 761]];
    tour.querySelectorAll('.shot-frame').forEach((frame) => {
      const layer = document.createElement('div');
      layer.className = 'shot-tabs';
      layer.setAttribute('aria-hidden', 'true');
      tabs.forEach(([left, right], i) => {
        const tab = document.createElement('button');
        tab.type = 'button';
        tab.tabIndex = -1;
        tab.style.left = `${(left / 13.2).toFixed(2)}%`;
        tab.style.width = `${((right - left) / 13.2).toFixed(2)}%`;
        tab.addEventListener('click', () => { if (rows[i].getAttribute('aria-expanded') !== 'true') open(rows[i], frame); });
        layer.append(tab);
      });
      frame.append(layer);
    });
  });

  // --- Tabs: which agent to set up --------------------------------------------------------------------
  document.querySelectorAll('[data-tabs]').forEach((root) => {
    const tabs = [...root.querySelectorAll('[role="tab"]')];
    const select = (tab, focus) => {
      tabs.forEach((t) => {
        const on = t === tab;
        t.setAttribute('aria-selected', String(on));
        t.tabIndex = on ? 0 : -1;
        show(document.getElementById(t.getAttribute('aria-controls')), on);
      });
      if (focus) tab.focus();
    };
    tabs.forEach((tab, i) => {
      tab.addEventListener('click', () => select(tab, false));
      tab.addEventListener('keydown', (e) => {
        const step = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[e.key];
        if (step) { e.preventDefault(); select(tabs[(i + step + tabs.length) % tabs.length], true); }
        if (e.key === 'Home') { e.preventDefault(); select(tabs[0], true); }
        if (e.key === 'End') { e.preventDefault(); select(tabs[tabs.length - 1], true); }
      });
    });
  });

  // --- Copy buttons -----------------------------------------------------------------------------------
  // data-copy names the element to copy; data-copy-visible copies the shown tab's code in its box.
  document.querySelectorAll('[data-copy], [data-copy-visible]').forEach((button) => {
    const label = button.querySelector('span');
    const idle = label ? label.textContent : '';
    button.addEventListener('click', async () => {
      const source = button.hasAttribute('data-copy-visible')
        ? button.closest('[data-tabs]').querySelector('[role="tabpanel"]:not([data-closed]) pre')
        : document.getElementById(button.dataset.copy);
      if (!source) return;
      const text = source.dataset.copyText || source.textContent.trim();
      try {
        await navigator.clipboard.writeText(text);
        button.dataset.done = '';
        if (label) label.textContent = 'Copied';
        setTimeout(() => { delete button.dataset.done; if (label) label.textContent = idle; }, 1800);
      } catch {
        const range = document.createRange(); // no clipboard access: select it for the user
        range.selectNodeContents(source);
        const selection = getSelection();
        selection.removeAllRanges();
        selection.addRange(range);
      }
    });
  });

  // --- The preview: plays while it is on screen; still for people who ask for less motion ---------------
  const preview = document.querySelector('video[data-preview]');
  if (preview) {
    const toggle = document.querySelector('[data-preview-toggle]');
    let wanted = !calm.matches, onScreen = false;
    const run = () => {
      if (wanted && onScreen && !document.hidden) preview.play().catch(() => {});
      else preview.pause();
      toggle.textContent = wanted ? 'Pause' : 'Play';
    };
    preview.controls = false;
    toggle.addEventListener('click', () => { wanted = !wanted; run(); });
    new IntersectionObserver(([entry]) => { onScreen = entry.isIntersecting; run(); }, { threshold: 0.25 }).observe(preview);
    document.addEventListener('visibilitychange', run);
    run();
  }

  // --- The latest release and the repository, from GitHub --------------------------------------------------
  const fill = (values) => {
    document.querySelectorAll('[data-release], [data-repo]').forEach((el) => {
      const key = el.dataset.release || el.dataset.repo;
      const value = values[key];
      if (value === undefined || value === null || value === '') return;
      if (el.dataset.attr) el.setAttribute(el.dataset.attr, value);
      else el.textContent = value;
    });
  };
  const getJson = (url) => fetch(url, { headers: { Accept: 'application/vnd.github+json' } })
    .then((r) => (r.ok ? r.json() : Promise.reject(new Error(String(r.status)))));
  const day = (date) => new Date(date).toLocaleDateString('en-GB', { day: 'numeric', month: 'long', year: 'numeric' });

  if (document.querySelector('[data-release]')) {
    getJson(`${api}/releases/latest`).then((release) => {
      const asset = (release.assets || []).find((a) => /^ZederiaSetup-.+\.exe$/i.test(a.name));
      if (!asset) return;
      fill({
        version: release.tag_name.replace(/^v/, ''),
        date: day(release.published_at),
        file: asset.name,
        url: asset.browser_download_url,
        size: `${Math.round(asset.size / 1048576)} MB`,
        sha256: (asset.digest || '').replace(/^sha256:/, ''),
        notes: release.html_url,
      });
    }).catch(() => {});
  }
  if (document.querySelector('[data-repo]')) {
    getJson(api).then((r) => fill({ updated: day(r.pushed_at) })).catch(() => {});
  }

  // --- Counting visits and clicks on the installer, without cookies --------------------------------------
  // supabase/migrations has the other end, which says what is kept. The key is not a secret: Supabase's
  // publishable keys are made to be in a page, and this one can call track() but not read the counts.
  const stats = { url: 'https://dtscdqwddhvczleoaspc.supabase.co', key: 'sb_publishable_vgqSD0umHExLvDTfjINPJA_MeVQwuw3' };
  const track = (event) => {
    if (location.hostname !== 'lestoqz.github.io' || navigator.webdriver) return;
    fetch(`${stats.url}/rest/v1/rpc/track`, {
      method: 'POST',
      headers: { apikey: stats.key, 'Content-Type': 'application/json' },
      body: JSON.stringify({ event }),
      keepalive: true, // the click's own request outlives the page
    }).catch(() => {});
  };
  track('visit');
  document.querySelectorAll('a[data-release="url"]').forEach((a) => a.addEventListener('click', () => track('download')));
})();
