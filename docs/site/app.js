const all = selector => document.querySelectorAll(selector);
const text = (selector, attribute) => {
    for (const el of all(selector)) {
        const english = attribute ? el.getAttribute(attribute) : el.textContent;
        el.dataset.original = english;
    }
};
text('[data-pt]');
text('[data-label]', 'aria-label');

let lang;
function language(next) {
    lang = next === 'pt' ? 'pt' : 'en';
    document.documentElement.lang = lang === 'pt' ? 'pt-BR' : 'en';
    for (const el of all('[data-pt]')) el.textContent = lang === 'pt' ? el.dataset.pt : el.dataset.original;
    for (const el of all('[data-label]')) el.setAttribute('aria-label', lang === 'pt' ? el.dataset.label : el.dataset.original);
    for (const b of all('[data-lang]')) b.setAttribute('aria-pressed', String(b.dataset.lang === lang));
    document.querySelector('#guide').hash = lang === 'pt' ? 'português-brasil' : '';
    try { localStorage.setItem('pb3-language', lang); } catch {}
}
let initial;
try { initial = localStorage.getItem('pb3-language'); } catch {}
language(initial);
for (const b of all('[data-lang]')) b.onclick = () => language(b.dataset.lang);

function choose(key, target) {
    for (const b of all('[data-' + key + ']')) {
        const active = target === b.dataset[key];
        b.setAttribute('aria-pressed', String(active));
        document.getElementById(b.dataset[key]).hidden = !active;
    }
}
for (const key of ['input', 'platform']) {
    for (const b of all('[data-' + key + ']')) {
        b.setAttribute('aria-controls', b.dataset[key]);
        b.onclick = () => choose(key, b.dataset[key]);
    }
}
if (navigator.userAgent.includes('Windows')) choose('platform', 'windows');

const toast = document.querySelector('.toast');
let clear;
for (const b of all('.copy')) {
    b.onclick = async () => {
        const block = b.parentElement.querySelector('code');
        try {
            await navigator.clipboard.writeText(block.textContent);
            toast.textContent = lang === 'pt' ? 'Comando copiado' : 'Copied to clipboard';
        } catch {
            window.getSelection().selectAllChildren(block);
            toast.textContent = lang === 'pt' ? 'Texto selecionado. Use Ctrl+C para copiar.' : 'Text selected. Press Ctrl+C to copy.';
        }
        clearTimeout(clear);
        clear = setTimeout(() => { toast.textContent = ''; }, 2600);
    };
}
