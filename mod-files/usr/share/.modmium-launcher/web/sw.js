// written by fd21d69f9adc05e461ac
// minimal service worker: caches the launcher shell so Chrome treats it as installable and it opens
// offline. API calls are never cached.
const CACHE = "modmium-v19";
const SHELL = ["/", "/app.js", "/style.css", "/icon-192.png", "/icon-512.png", "/icon-512-maskable.png", "/manifest.webmanifest"];

self.addEventListener("install", e => e.waitUntil(caches.open(CACHE).then(c => c.addAll(SHELL)).then(() => self.skipWaiting())));
self.addEventListener("activate", e => e.waitUntil(
  caches.keys().then(ks => Promise.all(ks.filter(k => k !== CACHE).map(k => caches.delete(k)))).then(() => self.clients.claim())
));
self.addEventListener("fetch", e => {
  const url = new URL(e.request.url);
  if (url.pathname.startsWith("/api/")) return;
  e.respondWith(fetch(e.request).catch(() => caches.match(e.request)));
});
