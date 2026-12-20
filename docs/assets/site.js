const $ = selector => document.querySelector(selector)
const icons = {
  menu: 'M3 6h18M3 12h18M3 18h18',
  sun: 'M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1.5 1.5m11 11L19 19M5 19l1.5-1.5m11-11L19 5M16 12a4 4 0 1 1-8 0 4 4 0 0 1 8 0',
  moon: 'M20 15a9 9 0 0 1-11-11A9 9 0 1 0 20 15Z',
  home: 'M3 10l9-7 9 7v11h-6v-7H9v7H3Z',
  box: 'M3 7l9-5 9 5v10l-9 5-9-5ZM3 7l9 5 9-5m-9 5v10M8 4.3l9 5',
  monitor: 'M2 4h20v13H2ZM12 17v4m-5 0h10',
  audio: 'M3 9h4l5-5v16l-5-5H3ZM16 8q4 4 0 8M19 5q6 7 0 14',
  server: 'M3 3h18v7H3ZM3 14h18v7H3ZM6 6.5h1m-1 11h1',
  arrow: 'M4 12h16m-7-7 7 7-7 7',
  settings: 'M3 7h5m4 0h9M3 17h10m4 0h4M8 4h4v6H8ZM13 14h4v6h-4Z',
  play: 'M3 10q.5-4 4-4h10q3.5 0 4 4l1 7q-1 4-6-1H8q-5 5-6 1ZM6 11h4m-2-2v4m7-1h.4m2-2h.4',
  key: 'M13 13a6 6 0 1 0-2-2L2 20v2h5v-3h3v-3ZM17 7h.4',
  map: 'M2 6l7-3 6 3 7-3v15l-7 3-6-3-7 3ZM9 3v15M15 6v15',
  chart: 'M3 3v18h18M6 8l5 1 4-4 6 11',
  log: 'M3 12a9 9 0 1 0 3-6L3 9m0-5v5h5m4-2v6l4 2',
  help: 'M22 12a10 10 0 1 1-20 0 10 10 0 1 1 20 0M9 9a3 3 0 1 1 4 3q-1 .5-1 2m0 3v.2',
  chat: 'M3 4h18v13H9l-6 4ZM7 9h10M7 12h6'
}
function icon(name) {
  return '<svg aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><path d="' + icons[name] + '"/></svg>'
}
function setTheme(light) {
  document.documentElement.classList.toggle('light', light)
  $('#theme').innerHTML = icon(light ? 'moon' : 'sun')
}
setTheme(localStorage.getItem('bo-theme') === 'light')
$('#theme').onclick = () => {
  const light = !document.documentElement.classList.contains('light')
  setTheme(light)
  localStorage.setItem('bo-theme', light ? 'light' : 'dark')
}

function menu(open) {
  document.body.classList.toggle('drawer', open)
  $('#menu').setAttribute('aria-expanded', String(open))
}
$('#menu').onclick = () => menu(!document.body.classList.contains('drawer'))
document.addEventListener('click', event => {
  if (event.target.closest('.search a')) $('.search .clear-button')?.click()
  if (event.target.closest('.sidebar a, .sidebar-mask, .bar a')) menu(false)
})
document.addEventListener('keydown', event => {
  if ($('#viewer').open) return
  if (event.key === 'Escape') {
    if ($('.search input')?.value) $('.search .clear-button')?.click()
    else menu(false)
  }
  if (event.key === '/' && !event.ctrlKey && !event.metaKey && !event.altKey && !event.target.matches('input,textarea')) {
    event.preventDefault()
    if (matchMedia('(max-width: 800px)').matches) menu(true)
    $('.search input')?.focus()
  }
})

const viewer = $('#viewer')
const frame = $('.viewer-frame')
const scale = $('#viewer-scale')
function showOriginal(original) {
  frame.classList.toggle('original', original)
  scale.textContent = original ? '适应屏幕' : '原始大小'
  frame.scrollTo(0, 0)
}
scale.onclick = () => showOriginal(!frame.classList.contains('original'))
$('#viewer-close').onclick = () => viewer.close()
viewer.onclick = event => {
  if (event.target === viewer || event.target === frame) viewer.close()
  if (event.target === frame.firstElementChild) scale.click()
}
window.addEventListener('hashchange', () => viewer.close())

function preview(button) {
  const img = button.querySelector('img')
  $('#viewer-caption').textContent = img.alt
  frame.firstElementChild.src = img.src
  frame.firstElementChild.alt = img.alt
  viewer.showModal()
  showOriginal(false)
}
document.addEventListener('click', event => {
  const button = event.target.closest('.guide-shot')
  if (button) preview(button)
})

function copyButton(pre) {
  const button = document.createElement('button')
  button.className = 'copy'
  button.textContent = '复制'
  button.onclick = async () => {
    const code = pre.querySelector('code')
    try {
      await navigator.clipboard.writeText(code.textContent)
      button.textContent = '已复制'
    } catch {
      window.getSelection().selectAllChildren(code)
      button.textContent = '已选中，请手动复制'
    }
    setTimeout(() => { button.textContent = '复制' }, 2200)
  }
  pre.append(button)
}

const navIcons = ['home','box','monitor','play','settings','audio','server','key','settings','map','chart','log','help','chat']
function render(vm) {
  const article = $('.markdown-section')
  const home = vm.route.path === '/'
  document.querySelectorAll('[data-icon]').forEach(el => { el.innerHTML = icon(el.dataset.icon) })
  const links = [...document.querySelectorAll('.sidebar-nav a')].filter(link => {
    if (link.getAttribute('href').startsWith('https://')) {
      link.target = '_blank'
      link.rel = 'noopener'
      if (!link.querySelector('svg')) link.insertAdjacentHTML('afterbegin', icon('arrow'))
      return false
    }
    return true
  })
  links.forEach((link, index) => {
    if (!link.querySelector('svg')) link.insertAdjacentHTML('afterbegin', icon(navIcons[index] || 'box'))
  })
  const current = links.findIndex(link => link.hash === '#' + vm.route.path)
  const title = article.querySelector('h1')
  document.title = (home ? '基岩行动' : title?.textContent || '页面未找到') + ' · 文档中心'
  if (home && title && !title.querySelector('.beta')) title.insertAdjacentHTML('beforeend','<small class="beta">BETA 3</small>')
  if (!home && title && current >= 0 && !article.querySelector('.crumb')) {
    const crumb = document.createElement('div')
    crumb.className = 'crumb'
    crumb.textContent = links[current].closest('ul').parentElement.firstChild.textContent.trim() + '   /   ' + links[current].textContent
    title.before(crumb)
  }
  const outline = $('#outline')
  outline.replaceChildren()
  if (!home) {
    article.querySelectorAll('h2 a.anchor').forEach(anchor => {
      const link = document.createElement('a')
      link.href = anchor.href
      link.textContent = anchor.textContent
      outline.append(link)
    })
  }
  article.querySelectorAll('pre').forEach(pre => {
    if (!pre.querySelector('.copy')) copyButton(pre)
  })
  article.querySelector('.pager')?.remove()
  if (current >= 0) {
    const pager = document.createElement('nav')
    pager.className = 'pager'
    for (const n of [current - 1, current + 1]) {
      if (!links[n]) continue
      const link = document.createElement('a')
      link.href = links[n].href
      link.textContent = n < current ? '←  ' + links[n].textContent : links[n].textContent + '  →'
      if (n > current) link.className = 'next'
      pager.append(link)
    }
    article.append(pager)
  }
  $('.search input')?.setAttribute('aria-label', '搜索文档')
}

// Set the final page width and table layout before Docsify measures deep links.
function layout(html, home) {
  document.body.classList.toggle('home', home)
  const article = document.createElement('template')
  article.innerHTML = html
  article.content.querySelectorAll('.routes a[href$=".md"]').forEach(link => {
    link.href = '#/' + link.getAttribute('href').replace(/\.md$/, '')
  })
  article.content.querySelectorAll('a[href*="BO-C1-example.zip"]').forEach(link => {
    link.href = new URL('assets/BO-C1-example.zip', document.baseURI).href
    link.download = 'BO-C1-example.zip'
  })
  // Keep screenshots readable as standard Markdown on GitHub, too.
  article.content.querySelectorAll('p > img[src*="assets/guide/"]:only-child').forEach(img => {
    const button = document.createElement('button')
    button.type = 'button'
    button.className = 'guide-shot'
    button.setAttribute('aria-haspopup', 'dialog')
    button.setAttribute('aria-label', '放大查看' + img.alt)
    const caption = document.createElement('span')
    caption.textContent = img.alt
    img.loading = 'lazy'
    img.replaceWith(button)
    button.append(img, caption)
  })
  // Preserve the column labels when narrow screens stack a table row.
  article.content.querySelectorAll('table').forEach(table => {
    const labels = [...table.querySelectorAll('th')].map(th => th.textContent)
    table.querySelectorAll('td:not([data-label])').forEach(cell => {
      cell.dataset.label = labels[cell.cellIndex] || ''
      const contents = document.createElement('span')
      contents.append(...cell.childNodes)
      cell.append(contents)
    })
  })
  return article.innerHTML
}

window.$docsify = {
  loadSidebar: true,
  alias: { '/.*/_sidebar.md': '/_sidebar.md' },
  relativePath: true,
  auto2top: true,
  topMargin: 80,
  subMaxLevel: 0,
  notFoundPage: '404.md',
  search: {
    namespace: 'bedrockops-beta3-r12',
    placeholder: '搜索文档…',
    noData: '没有匹配结果，请换个关键词',
    hideOtherSidebarContent: true,
    depth: 3,
    maxAge: 60 * 60 * 1000
  },
  plugins: [(hook, vm) => {
    hook.afterEach(html => layout(html, vm.route.path === '/'))
    hook.doneEach(() => render(vm))
  }]
}
