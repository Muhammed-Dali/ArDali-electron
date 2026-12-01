(function (document, location) {
  const root = document.querySelector('article, main, [role="main"]') || document.body;
  if (!root) return null;
  const blocks = [...root.querySelectorAll('h1,h2,h3,p,blockquote,pre,li')]
    .map(node => ({tag: node.tagName.toLowerCase(), text: (node.innerText || '').replace(/\s+/g, ' ').trim()}))
    .filter(item => item.text.length >= 20).slice(0, 500);
  const length = blocks.reduce((total, item) => total + item.text.length, 0);
  if (blocks.length < 3 || length < 300) return null;
  return {title: (document.querySelector('article h1, main h1, h1')?.innerText || document.title || '').trim(),
          site: location.hostname, url: location.href, blocks};
})
