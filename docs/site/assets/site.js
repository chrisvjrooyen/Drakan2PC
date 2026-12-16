document.documentElement.classList.add('js');

const primary = document.querySelector('.primary');
const navToggle = document.querySelector('.nav-toggle');
navToggle.hidden = false;
function setNav(open) {
  primary.classList.toggle('is-open', open);
  navToggle.setAttribute('aria-expanded', String(open));
}
navToggle.addEventListener('click', () => {
  setNav(!primary.classList.contains('is-open'));
  if (primary.classList.contains('is-open')) primary.querySelector('a').focus();
});
document.addEventListener('click', event => {
  if (!navToggle.contains(event.target)) setNav(false);
});
document.addEventListener('keydown', event => {
  if (event.key === 'Escape' && primary.classList.contains('is-open')) {
    setNav(false);
    navToggle.focus();
  }
});

const hero = document.querySelector('.hero');
if (hero) {
  const embers = hero.querySelector('.embers');
  const motion = hero.querySelector('.motion');
  for (let i = 0; i < 54; i++) {
    const spark = document.createElement('i');
    spark.style.left = Math.random() * 100 + '%';
    spark.style.animationDuration = (6 + Math.random() * 9) + 's';
    spark.style.animationDelay = -Math.random() * 15 + 's';
    embers.append(spark);
  }
  motion.hidden = false;
  motion.addEventListener('click', () => {
    const paused = hero.classList.toggle('still');
    motion.title = paused ? 'Resume scene' : 'Pause scene';
    motion.setAttribute('aria-label', motion.title);
  });
  if ('IntersectionObserver' in window) {
    new IntersectionObserver(([entry]) => hero.classList.toggle('offscreen', !entry.isIntersecting)).observe(hero);
  }
  const sections = [hero, document.getElementById('features'), document.getElementById('guides')];
  const links = [...primary.querySelectorAll('a')];
  links[0].href = '#main';
  links[1].href = '#features';
  links[2].href = '#guides';
  function markSection() {
    const atEnd = window.innerHeight + window.scrollY >= document.documentElement.scrollHeight - 2;
    const index = atEnd ? 2 : sections.findLastIndex(section => section.getBoundingClientRect().top < innerHeight * .45);
    links.forEach((link, i) => {
      if (i === index) link.setAttribute('aria-current', 'location');
      else link.removeAttribute('aria-current');
    });
  }
  window.addEventListener('scroll', markSection, {passive: true});
  markSection();
} else if (document.body.classList.contains('documentation')) {
  const index = location.pathname.includes('/development/') ? 3 : 2;
  primary.querySelectorAll('a')[index].setAttribute('aria-current', 'location');
}

// Captures stay external. Animations load only when requested, including with reduced motion enabled.
document.querySelectorAll('.animation-toggle').forEach(button => {
  button.hidden = false;
  const picture = button.closest('figure').querySelector('img');
  const poster = picture.src;
  button.addEventListener('click', () => {
    const playing = button.getAttribute('aria-pressed') !== 'true';
    picture.src = playing ? button.dataset.animation : poster;
    button.setAttribute('aria-pressed', String(playing));
    button.textContent = playing ? 'Stop animation' : 'Play animation';
  });
});

document.querySelectorAll('.compare').forEach(figure => {
  const stage = figure.querySelector('.compare-stage');
  const range = figure.querySelector('.compare-range');
  const before = figure.querySelector('.compare-before');
  const after = figure.querySelector('.compare-after');
  range.addEventListener('input', () => stage.style.setProperty('--pos', range.value + '%'));
  figure.querySelectorAll('.compare-tab').forEach(tab => tab.addEventListener('click', () => {
    figure.querySelectorAll('.compare-tab').forEach(other => other.setAttribute('aria-pressed', String(other === tab)));
    before.src = tab.dataset.before;
    after.src = tab.dataset.after;
    before.alt = tab.textContent + ': ' + figure.dataset.beforeLabel;
    after.alt = tab.textContent + ': ' + figure.dataset.afterLabel;
  }));
});

// Clips play while on screen, unless reduced motion is requested; the button always works.
const reduceMotion = matchMedia('(prefers-reduced-motion: reduce)').matches;
document.querySelectorAll('.media-video').forEach(figure => {
  const video = figure.querySelector('video');
  const button = figure.querySelector('.video-toggle');
  video.removeAttribute('controls');
  button.hidden = false;
  const sync = () => {
    button.textContent = video.paused ? 'Play' : 'Pause';
    button.setAttribute('aria-pressed', String(!video.paused));
  };
  video.addEventListener('play', sync);
  video.addEventListener('pause', sync);
  button.addEventListener('click', () => {
    figure.dataset.chosen = 'true';
    if (video.paused) video.play().catch(() => {});
    else video.pause();
  });
  if (reduceMotion || !('IntersectionObserver' in window)) return;
  new IntersectionObserver(([entry]) => {
    if (figure.dataset.chosen) return;
    if (entry.isIntersecting) video.play().catch(() => {});
    else video.pause();
  }, {threshold: 0.4}).observe(video);
});

// Looping feature clips play like GIFs; with reduced motion they wait on their poster with controls.
document.querySelectorAll('.media-loop video').forEach(video => {
  if (!reduceMotion) return;
  video.removeAttribute('autoplay');
  video.pause();
  video.controls = true;
});

// Home "What's new" explorer: vertical tabs. Without JavaScript every panel stays visible in order.
document.querySelectorAll('[data-explorer]').forEach(explorer => {
  const tabs = [...explorer.querySelectorAll('[role="tab"]')];
  const panelOf = tab => document.getElementById(tab.getAttribute('aria-controls'));
  const panels = explorer.querySelector('.explorer-panels');
  const list = explorer.querySelector('.explorer-tabs');
  // Scroll only the tab list (scrollIntoView would also move the page).
  function reveal(tab) {
    const top = tab.getBoundingClientRect().top - list.getBoundingClientRect().top;
    if (top < 0 || top + tab.offsetHeight > list.clientHeight) list.scrollTop += top - list.clientHeight / 3;
  }
  explorer.classList.add('js-explorer');
  function select(tab, focus) {
    tabs.forEach(other => {
      const on = other === tab;
      other.setAttribute('aria-selected', String(on));
      other.tabIndex = on ? 0 : -1;
      const panel = panelOf(other);
      panel.hidden = !on;
      panel.querySelectorAll('.media-loop video').forEach(video => {
        if (!on) video.pause();
        else if (!reduceMotion) video.play().catch(() => {});
      });
      if (!on) panel.querySelectorAll('.media-video video').forEach(video => video.pause());
    });
    if (focus) {
      tab.focus({preventScroll: true});
      reveal(tab);
    }
  }
  tabs.forEach((tab, i) => {
    tab.addEventListener('click', () => {
      select(tab);
      // The panel area scrolls on its own; start each newly opened panel at its top.
      panels.scrollTop = 0;
      if (explorer.getBoundingClientRect().top < 0) explorer.scrollIntoView({block: 'start', behavior: reduceMotion ? 'auto' : 'smooth'});
    });
    tab.addEventListener('keydown', event => {
      const step = {ArrowDown: 1, ArrowRight: 1, ArrowUp: -1, ArrowLeft: -1}[event.key];
      let next = step === undefined ? null : tabs[(i + step + tabs.length) % tabs.length];
      if (event.key === 'Home') next = tabs[0];
      if (event.key === 'End') next = tabs[tabs.length - 1];
      if (!next) return;
      event.preventDefault();
      select(next, true);
    });
  });
  const linked = tabs.find(tab => '#' + tab.getAttribute('aria-controls') === location.hash);
  select(linked || tabs[0]);
  if (linked) {
    // The browser's own jump to the hash lands inside the panel; frame the whole explorer instead, once loaded too.
    const frame = () => {
      explorer.scrollIntoView();
      panels.scrollTop = 0;
      reveal(linked);
      // The hash jump focuses the panel; drop that so no focus ring sits around it.
      if (document.activeElement === panelOf(linked)) document.activeElement.blur();
    };
    frame();
    addEventListener('load', frame, {once: true});
  }
});

const mediaDialog = document.querySelector('.media-dialog');
const enlarged = mediaDialog.querySelector('img');
const clip = mediaDialog.querySelector('video');
function openMedia({image, video, poster, alt, caption}) {
  enlarged.hidden = !image;
  clip.hidden = !video;
  if (image) {
    enlarged.src = image;
    enlarged.alt = alt;
  } else {
    clip.poster = poster;
    clip.src = video;
    clip.setAttribute('aria-label', alt);
    clip.controls = reduceMotion;
    if (!reduceMotion) clip.play().catch(() => {});
  }
  mediaDialog.querySelector('.media-description').textContent = caption;
  mediaDialog.showModal();
}
document.querySelectorAll('.media-enlarge').forEach(link => {
  link.addEventListener('click', event => {
    event.preventDefault();
    openMedia({image: link.href, alt: link.querySelector('img').alt, caption: link.closest('figure').querySelector('figcaption').textContent});
  });
});
document.querySelectorAll('.feature-clip').forEach(link => {
  link.setAttribute('aria-haspopup', 'dialog');
  link.addEventListener('click', event => {
    event.preventDefault();
    openMedia({video: link.href, poster: link.dataset.poster, alt: link.dataset.alt, caption: link.dataset.caption});
  });
});
mediaDialog.querySelector('.media-close').addEventListener('click', () => mediaDialog.close());
mediaDialog.addEventListener('close', () => {
  enlarged.removeAttribute('src');
  clip.pause();
  clip.removeAttribute('src');
  clip.load();
});

const menu = document.querySelector('.doc-menu');
menu?.addEventListener('click', () => {
  const open = menu.getAttribute('aria-expanded') !== 'true';
  menu.setAttribute('aria-expanded', String(open));
  document.querySelector('.sidebar').classList.toggle('is-open', open);
});

// Tables retain native table semantics; only the surrounding region scrolls.
document.querySelectorAll('.prose table').forEach(table => {
  const wrapper = document.createElement('div');
  wrapper.className = 'table-scroll';
  wrapper.tabIndex = 0;
  wrapper.setAttribute('role', 'region');
  wrapper.setAttribute('aria-label', 'Scrollable table');
  table.before(wrapper);
  wrapper.append(table);
});

if (navigator.clipboard) document.querySelectorAll('.prose pre, .flow-step pre').forEach(pre => {
  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'copy-code';
  button.textContent = 'Copy code';
  button.addEventListener('click', async () => {
    try {
      await navigator.clipboard.writeText(pre.textContent);
      button.textContent = 'Copied';
    } catch (_) {
      button.textContent = 'Select the code to copy';
    }
    setTimeout(() => { button.textContent = 'Copy code'; }, 2500);
  });
  pre.after(button);
});

const dialog = document.querySelector('.search-dialog');
const input = document.getElementById('search-input');
const results = document.getElementById('search-results');
const status = document.getElementById('search-status');
const base = new URL(document.body.dataset.base + '/', location.href);
let searchIndex;
let searchRequest;

async function loadIndex() {
  if (searchIndex) return searchIndex;
  if (!searchRequest) {
    searchRequest = fetch(new URL('search-index.json', base)).then(response => {
      if (!response.ok) throw new Error('Search index unavailable');
      return response.json();
    }).then(data => { searchIndex = data; return data; }).catch(error => {
      searchRequest = null;
      throw error;
    });
  }
  return searchRequest;
}

async function search() {
  const query = input.value.trim().toLocaleLowerCase();
  results.replaceChildren();
  if (!query) {
    status.textContent = 'Search player guides and developer documentation.';
    return;
  }
  status.textContent = 'Searching…';
  try {
    const index = await loadIndex();
    if (input.value.trim().toLocaleLowerCase() !== query) return;
    const terms = query.split(/\s+/);
    const matches = index.map(page => {
      const title = page.title.toLocaleLowerCase();
      const body = page.text.toLocaleLowerCase();
      if (!terms.every(term => (title + ' ' + body).includes(term))) return null;
      return {page, score: terms.reduce((sum, term) => sum + (title.includes(term) ? 10 : 1), 0)};
    }).filter(Boolean).sort((a, b) => b.score - a.score).slice(0, 12);
    status.textContent = matches.length ? `${matches.length} result${matches.length === 1 ? '' : 's'}` : 'No results. Try a shorter phrase, or browse the guides.';
    for (const {page} of matches) {
      const li = document.createElement('li');
      const link = document.createElement('a');
      link.href = new URL(page.url, base).href;
      const title = document.createElement('strong');
      title.textContent = page.title;
      const summary = document.createElement('span');
      summary.textContent = page.description;
      link.append(title, summary);
      li.append(link);
      results.append(li);
    }
  } catch (_) {
    status.textContent = 'Search could not load. Try again or use the guide navigation.';
  }
}

function openSearch() {
  if (dialog.open) return;
  dialog.showModal();
  input.focus();
  search();
}
document.querySelectorAll('.search-open').forEach(button => { button.hidden = false; button.addEventListener('click', openSearch); });
document.querySelector('.search-close').addEventListener('click', () => dialog.close());
dialog.addEventListener('click', event => {
  if (event.target !== dialog) return;
  const bounds = dialog.getBoundingClientRect();
  if (event.clientX < bounds.left || event.clientX > bounds.right ||
      event.clientY < bounds.top || event.clientY > bounds.bottom) dialog.close();
});
// A search field otherwise consumes the first Escape to clear its value in Chrome.
input.addEventListener('keydown', event => {
  if (event.key === 'Escape') {
    event.preventDefault();
    dialog.close();
  }
});
input.addEventListener('input', search);
document.addEventListener('keydown', event => {
  if (event.key === '/' && !event.ctrlKey && !event.metaKey && !event.altKey && !event.target.closest('input, textarea, [contenteditable="true"]')) {
    event.preventDefault();
    openSearch();
  }
});

// Theme: the inline head script sets data-theme before first paint; this keeps the toggle and the choice in sync.
const root = document.documentElement;
const themeToggle = document.querySelector('.theme-toggle');
function showTheme() {
  const light = root.dataset.theme === 'light';
  themeToggle.setAttribute('aria-label', light ? 'Switch to dark theme' : 'Switch to light theme');
  themeToggle.setAttribute('aria-pressed', String(light));
  document.querySelector('meta[name="theme-color"]').content = light ? '#f7f3eb' : '#0e0f18';
}
themeToggle.addEventListener('click', () => {
  root.dataset.theme = root.dataset.theme === 'light' ? 'dark' : 'light';
  try { localStorage.setItem('drakan-theme', root.dataset.theme); } catch (_) {}
  showTheme();
});
showTheme();

// Install flow: one step at a time for the chosen platform. Without JavaScript every list stays visible.
const flow = document.querySelector('[data-flow]');
if (flow) {
  const lists = [...flow.querySelectorAll('.flow-steps')];
  const platforms = [...flow.querySelectorAll('.flow-platform')];
  const progress = flow.querySelector('.flow-progress');
  const bar = progress.querySelector('.flow-bar span');
  const nav = flow.querySelector('.flow-nav');
  const back = nav.querySelector('.flow-back');
  const next = nav.querySelector('.flow-next');
  let steps = [];
  let at = 0;
  flow.classList.add('is-interactive');
  lists.forEach(list => { list.hidden = true; });
  function show() {
    steps.forEach((step, i) => { step.hidden = i !== at; });
    progress.querySelector('.flow-count').textContent = `Step ${at + 1} of ${steps.length}: ${steps[at].querySelector('h2').textContent}`;
    bar.style.width = ((at + 1) / steps.length * 100) + '%';
    back.disabled = at === 0;
    next.hidden = at === steps.length - 1;
  }
  function choose(name, focus) {
    platforms.forEach(button => button.setAttribute('aria-pressed', String(button.dataset.platform === name)));
    lists.forEach(list => { list.hidden = list.dataset.platform !== name; });
    steps = [...flow.querySelectorAll(`.flow-steps[data-platform="${name}"] .flow-step`)];
    at = 0;
    progress.hidden = nav.hidden = false;
    show();
    if (focus) steps[0].querySelector('h2').scrollIntoView({block: 'center', behavior: reduceMotion ? 'auto' : 'smooth'});
  }
  platforms.forEach(button => button.addEventListener('click', () => choose(button.dataset.platform, true)));
  back.addEventListener('click', () => { at = Math.max(0, at - 1); show(); });
  next.addEventListener('click', () => { at = Math.min(steps.length - 1, at + 1); show(); });
  const guess = ['Android', 'Linux', 'Windows'].find(name => navigator.userAgent.includes(name));
  if (guess) choose(guess.toLowerCase(), false);
}
