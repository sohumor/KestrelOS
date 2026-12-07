/* Host regression tests for the JavaScript <-> DOM compatibility layer. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../libweb/dom.h"
#include "../libweb/jsdom.h"
#include "../libweb/ws.h"

static int checks;
static int failures;
static char console_text[512];
static int fetch_calls;
static int beacon_calls;

#define CHECK(expr, name) do {                                               \
    checks++;                                                                 \
    if (!(expr)) {                                                            \
        failures++;                                                           \
        printf("FAIL %s\n", name);                                            \
    }                                                                         \
} while (0)

static void print_sink(void *user, const char *text)
{
    unsigned long n = strlen(console_text);
    (void)user;
    if (n && n + 1 < sizeof(console_text))
        console_text[n++] = '\n';
    snprintf(console_text + n, sizeof(console_text) - n, "%s", text);
}

static char *copy_text(const char *s)
{
    unsigned long n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int fetch_sink(void *user, const char *url, const char *method,
                      const void *body, unsigned long body_len,
                      const char *content_type, const char *accept,
                      const char *extra_headers,
                      const char *mode, const char *credentials,
                      const char *redirect,
                      struct jsdom_fetch_response *out,
                      char *err, unsigned long errsz)
{
    static const char payload[] =
        "{\"message\":\"FETCH-OK\",\"count\":2}";
    static const unsigned char wasm[] = {
        0,97,115,109,1,0,0,0,
        1,7,1,96,2,127,127,1,127,
        3,2,1,0,7,7,1,3,97,100,100,0,0,
        10,9,1,7,0,32,0,32,1,106,11
    };
    (void)user; (void)err; (void)errsz;

    if (!strcmp(url, "https://example.test/beacon") &&
        !strcmp(method, "POST") && body_len == 6 &&
        !memcmp(body, "BEACON", 6) && content_type &&
        !strcmp(content_type, "text/plain;charset=UTF-8") &&
        !strcmp(mode, "no-cors") &&
        !strcmp(credentials, "include") &&
        !strcmp(redirect, "follow")) {
        beacon_calls++;
        memset(out, 0, sizeof(*out));
        out->status = 204;
        out->status_text = copy_text("No Content");
        out->url = copy_text(url);
        out->content_type = copy_text("text/plain");
        out->body = copy_text("");
        return out->status_text && out->url && out->content_type && out->body
            ? 0 : -1;
    }
    fetch_calls++;
    if (!strcmp(url, "https://example.test/module.wasm") &&
        !strcmp(method, "GET") && !body_len) {
        memset(out, 0, sizeof(*out));
        out->status = 200;
        out->status_text = copy_text("OK");
        out->url = copy_text(url);
        out->content_type = copy_text("application/wasm");
        out->body = (char *)malloc(sizeof(wasm));
        if (out->body)
            memcpy(out->body, wasm, sizeof(wasm));
        out->body_len = sizeof(wasm);
        return out->status_text && out->url && out->content_type && out->body
            ? 0 : -1;
    }
    if (strcmp(url, "https://example.test/api/data") ||
        strcmp(method, "POST") || body_len != 3 ||
        memcmp(body, "q=1", 3) ||
        !content_type ||
        strcmp(content_type, "text/plain;charset=UTF-8") ||
        !accept || strcmp(accept, "application/json") ||
        !extra_headers || strcmp(extra_headers,
                                 "x-kestrel: runtime\r\n") ||
        strcmp(mode, "cors") ||
        strcmp(credentials, "same-origin") ||
        strcmp(redirect, "follow"))
        return -1;
    memset(out, 0, sizeof(*out));
    out->status = 201;
    out->status_text = copy_text("Created");
    out->url = copy_text(url);
    out->content_type = copy_text("application/json");
    out->body = copy_text(payload);
    out->body_len = sizeof(payload) - 1;
    out->redirected = 1;
    return out->status_text && out->url && out->content_type && out->body
        ? 0 : -1;
}

static struct dom_node *test_box_target;
static int scroll_hook_calls;
static double scroll_hook_x, scroll_hook_y;
static char clip_hook_buf[128];
static int clip_write_calls;

static int test_box_rect(void *user, struct dom_node *node,
                         float *x, float *y, float *w, float *h)
{
    (void)user;
    if (node == test_box_target) {
        *x = 12.0f;
        *y = 24.0f;
        *w = 180.0f;
        *h = 64.0f;
        return 1;
    }
    return 0;
}

static void test_scroll_hook(void *user, double x, double y)
{
    (void)user;
    scroll_hook_calls++;
    scroll_hook_x = x;
    scroll_hook_y = y;
}

static int test_clip_write(void *user, const char *text, unsigned long len)
{
    (void)user;
    if (len >= sizeof(clip_hook_buf))
        return -1;
    memcpy(clip_hook_buf, text, len);
    clip_hook_buf[len] = 0;
    clip_write_calls++;
    return 0;
}

static char *test_clip_read(void *user, unsigned long *len_out)
{
    unsigned long n = strlen(clip_hook_buf);
    char *copy = (char *)malloc(n + 1);
    (void)user;
    if (copy)
        memcpy(copy, clip_hook_buf, n + 1);
    if (len_out)
        *len_out = copy ? n : 0;
    return copy;
}

static void test_wave5b_features(void)
{
    struct jsdom_config cfg;
    struct dom_document *doc;
    struct dom_node *cv_node;
    struct jsdom *j;
    char err[256];

    /* 1. Selectors, contextual SVG/template/DOMParser, classList/dataset/style/getComputedStyle */
    {
        static const char html[] =
            "<!doctype html><html><head>"
            "<style>"
            "body { color: rgb(10, 20, 30); --accent: #336699; }"
            "#box .item { display: flex; opacity: 0.5; grid-template-columns: 1fr 2fr; }"
            "#box > p.first + p { border-radius: 6px; background-color: var(--accent); }"
            "</style>"
            "</head><body>"
            "<div id='box'>"
            "  <p class='first item a' data-role='alpha-one'>one</p>"
            "  <p class='second item b' data-role='beta-two'>two</p>"
            "  <span class='skip' data-role='gamma-end'>three</span>"
            "</div>"
            "<svg id='stage'></svg>"
            "<template id='tpl'><span class='in'>hello</span></template>"
            "<canvas id='cv' width='40' height='30'></canvas>"
            "<canvas id='huge' width='9999' height='9999'></canvas>"
            "</body></html>";

        doc = html_parse_document(html, sizeof(html) - 1);
        CHECK(doc != 0, "wave5b html parsed");
        memset(&cfg, 0, sizeof(cfg));
        cfg.url = "https://example.test/wave5b";
        cfg.viewport_width = 800;
        cfg.viewport_height = 600;
        j = jsdom_new(doc, &cfg);
        CHECK(j != 0, "wave5b jsdom created");

        CHECK(jsdom_eval(j,
              "var q1 = document.querySelectorAll('#box > p.first + p');"
              "if (q1.length !== 1 || q1[0].textContent !== 'two') throw Error('adj');"
              "var q2 = document.querySelectorAll('#box > p.first ~ span');"
              "if (q2.length !== 1 || !q2[0].matches('.skip[data-role$=end]')) throw Error('sib');"
              "var q3 = document.querySelectorAll('#box > :nth-child(2):not(.skip)');"
              "if (q3.length !== 1 || q3[0].closest('#box').id !== 'box') throw Error('nth-not');"
              "var q4 = document.querySelectorAll('[data-role^=alpha],[data-role*=beta]');"
              "if (q4.length !== 2) throw Error('attr-ops');"
              "var syntaxErr = false;"
              "try { document.querySelectorAll('div >> span'); }"
              "catch (e) { syntaxErr = (e instanceof DOMException && e.name === 'SyntaxError'); }"
              "if (!syntaxErr) throw Error('syntaxerr');",
              "selectors.js", err, sizeof(err)) == 0,
              err[0] ? err : "CSS selector combinators, pseudo-classes and SyntaxError");

        CHECK(jsdom_eval(j,
              "var svg = document.getElementById('stage');"
              "svg.innerHTML = '<circle cx=\"5\" cy=\"5\" r=\"3\"/><path d=\"M0 0\"/>';"
              "svg.insertAdjacentHTML('beforeend', '<rect width=\"2\" height=\"2\"/>');"
              "if (svg.children.length !== 3 ||"
              " svg.firstElementChild.namespaceURI !== 'http://www.w3.org/2000/svg' ||"
              " svg.lastElementChild.localName !== 'rect' ||"
              " svg.lastElementChild.namespaceURI !== 'http://www.w3.org/2000/svg')"
              " throw Error('svg ctx');"
              "var tpl = document.getElementById('tpl');"
              "if (!(tpl instanceof HTMLTemplateElement) ||"
              " tpl.childNodes.length !== 0 ||"
              " !(tpl.content instanceof DocumentFragment) ||"
              " tpl.content.firstChild.className !== 'in')"
              " throw Error('template initial');"
              "tpl.innerHTML = '<b data-k=\"9\">bold</b>';"
              "if (tpl.content.firstChild.tagName !== 'B' ||"
              " tpl.innerHTML.indexOf('<b') < 0 ||"
              " tpl.cloneNode(true).content.firstChild.textContent !== 'bold')"
              " throw Error('template roundtrip');"
              "var dp = new DOMParser();"
              "var hdoc = dp.parseFromString('<section id=s>ok</section>', 'text/html');"
              "if (hdoc.contentType !== 'text/html' || hdoc.getElementById('s').textContent !== 'ok')"
              " throw Error('domparser html');"
              "var sdoc = dp.parseFromString('<svg viewBox=\"0 0 10 10\"><circle r=\"4\"/></svg>', 'image/svg+xml');"
              "if (sdoc.contentType !== 'image/svg+xml' ||"
              " sdoc.documentElement.namespaceURI !== 'http://www.w3.org/2000/svg' ||"
              " sdoc.querySelector('circle').namespaceURI !== 'http://www.w3.org/2000/svg')"
              " throw Error('domparser svg');"
              "var xdoc = dp.parseFromString('<root><item name=\"a&amp;b\"/></root>', 'text/xml');"
              "if (xdoc.contentType !== 'text/xml' ||"
              " xdoc.querySelector('item').getAttribute('name') !== 'a&b')"
              " throw Error('domparser xml');",
              "markup.js", err, sizeof(err)) == 0,
              err[0] ? err : "Contextual SVG, <template>.content, and DOMParser");

        CHECK(jsdom_eval(j,
              "var p1 = document.querySelector('#box p.first');"
              "var cl = p1.classList;"
              "if (cl !== p1.classList || cl[0] !== 'first' || cl[2] !== 'a')"
              " throw Error('classlist id/idx');"
              "p1.className = 'alpha beta';"
              "if (cl.length !== 2 || cl[0] !== 'alpha' || cl[1] !== 'beta' || cl[2] !== undefined)"
              " throw Error('classlist live sync');"
              "p1.className = 'first item a';"
              "if (cl.length !== 3 || cl[0] !== 'first') throw Error('classlist restore');"
              "p1.dataset.userId = '77';"
              "if (p1.getAttribute('data-user-id') !== '77' ||"
              " document.querySelector('[data-user-id=\"77\"]') !== p1)"
              " throw Error('dataset two-way');"
              "delete p1.dataset.userId;"
              "p1.getAttribute('data-user-id');"
              "if (p1.hasAttribute('data-user-id')) throw Error('dataset delete');"
              "p1.style.backgroundColor = '#112233';"
              "p1.style.borderRadius = '4px';"
              "if (p1.style !== p1.style || p1.style.backgroundColor !== '#112233' ||"
              " p1.style.borderRadius !== '4px')"
              " throw Error('style props');"
              "p1.style.backgroundColor = null;"
              "if (p1.style.backgroundColor !== '') throw Error('style clear');"
              "var p2 = document.querySelector('#box p.second');"
              "var cs = getComputedStyle(p2);"
              "if (cs.display !== 'flex' || cs.opacity !== '0.5' ||"
              " cs.color !== 'rgb(10, 20, 30)' ||"
              " cs.backgroundColor !== 'rgb(51, 102, 153)' ||"
              " cs['border-radius'] !== '6px' ||"
              " cs.gridTemplateColumns !== '1fr 2fr' ||"
              " cs.getPropertyValue('--accent') !== '#336699')"
              " throw Error('getComputedStyle: ' + cs.display + '/' + cs.backgroundColor + '/' + cs['border-radius']);",
              "cssom.js", err, sizeof(err)) == 0,
              err[0] ? err : "classList identity, dataset two-way sync, style, and getComputedStyle");

        CHECK(jsdom_eval(j,
              "var cv = document.getElementById('cv');"
              "var huge = document.getElementById('huge');"
              "var hctx = huge.getContext('2d');"
              "if (huge.width > 2048 || huge.height > 2048)"
              " throw Error('canvas clamp');"
              "if (!(cv instanceof HTMLCanvasElement) || cv.width !== 40 || cv.height !== 30)"
              " throw Error('canvas dims');"
              "var ctx = cv.getContext('2d');"
              "if (!(ctx instanceof CanvasRenderingContext2D) ||"
              " ctx !== cv.getContext('2d') || ctx.canvas !== cv ||"
              " cv.getContext('webgl') !== null)"
              " throw Error('canvas ctx identity');"
              "ctx.fillStyle = '#ff0000'; ctx.fillRect(2, 2, 10, 10);"
              "ctx.clearRect(4, 4, 2, 2);"
              "ctx.save(); ctx.translate(15, 5); ctx.scale(2, 2);"
              "ctx.fillStyle = 'rgba(0, 255, 0, 0.5)'; ctx.fillRect(0, 0, 3, 3);"
              "ctx.restore();"
              "if (ctx.fillStyle !== '#ff0000') throw Error('canvas save/restore');"
              "ctx.beginPath(); ctx.moveTo(2, 20); ctx.lineTo(12, 20); ctx.lineTo(7, 28);"
              "ctx.closePath(); ctx.fillStyle = '#0000ff'; ctx.fill();"
              "ctx.beginPath(); ctx.arc(28, 22, 5, 0, 6.2831853, false);"
              "ctx.fillStyle = 'rgb(255, 255, 0)'; ctx.fill();"
              "ctx.beginPath(); ctx.moveTo(15, 20); ctx.bezierCurveTo(16, 15, 20, 15, 21, 20);"
              "ctx.strokeStyle = '#ffffff'; ctx.lineWidth = 2; ctx.stroke();"
              "ctx.fillStyle = '#00ff00'; ctx.font = '14px monospace';"
              "if (ctx.measureText('Hi').width <= 0) throw Error('measureText');"
              "ctx.fillText('Hi', 2, 16);"
              "var id = ctx.createImageData(2, 2);"
              "id.data[0] = 12; id.data[1] = 34; id.data[2] = 56; id.data[3] = 255;"
              "ctx.putImageData(id, 36, 26);"
              "var got = ctx.getImageData(36, 26, 1, 1);"
              "if (got.data[0] !== 12 || got.data[1] !== 34 || got.data[2] !== 56 || got.data[3] !== 255)"
              " throw Error('put/getImageData');"
              "var url = cv.toDataURL('image/png');"
              "if (url.indexOf('data:image/png;base64,') !== 0)"
              " throw Error('toDataURL prefix');"
              "var raw = atob(url.split(',')[1]);"
              "if (raw.charCodeAt(0) !== 0x89 || raw.charCodeAt(1) !== 80 ||"
              " raw.charCodeAt(2) !== 78 || raw.charCodeAt(3) !== 71)"
              " throw Error('png sig');",
              "canvas.js", err, sizeof(err)) == 0,
              err[0] ? err : "HTMLCanvasElement and CanvasRenderingContext2D");

        cv_node = dom_get_element_by_id(doc, "cv");
        CHECK(cv_node && cv_node->canvas && cv_node->canvas->w == 40 &&
              cv_node->canvas->h == 30 &&
              cv_node->canvas->px[2 * 40 + 2] == 0x00FF0000u &&
              cv_node->canvas->alpha[2 * 40 + 2] == 255 &&
              cv_node->canvas->alpha[4 * 40 + 4] == 0 &&
              cv_node->canvas->px[24 * 40 + 7] == 0x000000FFu &&
              cv_node->canvas->px[22 * 40 + 28] == 0x00FFFF00u,
              "canvas pixels materialized directly onto struct dom_canvas");
        CHECK(jsdom_dirty(j) != 0, "canvas draw marks document dirty");

        jsdom_free(j);
        dom_document_free(doc);
    }

    /* 2. Geometry, Scroll, Viewport, Observers, CustomEvent, Clipboard */
    {
        static const char html2[] =
            "<!doctype html><html><body><div id='target'>box</div></body></html>";

        doc = html_parse_document(html2, sizeof(html2) - 1);
        test_box_target = dom_get_element_by_id(doc, "target");
        scroll_hook_calls = 0;
        scroll_hook_x = 0.0;
        scroll_hook_y = 0.0;
        clip_hook_buf[0] = 0;
        clip_write_calls = 0;

        memset(&cfg, 0, sizeof(cfg));
        cfg.url = "https://example.test/runtime";
        cfg.viewport_width = 900;
        cfg.viewport_height = 620;
        cfg.get_box_rect = test_box_rect;
        cfg.scroll_cb = test_scroll_hook;
        cfg.clipboard_write = test_clip_write;
        cfg.clipboard_read = test_clip_read;
        j = jsdom_new(doc, &cfg);
        CHECK(j != 0, "wave5b runtime jsdom created");

        CHECK(jsdom_eval(j,
              "var t = document.getElementById('target');"
              "var rect = t.getBoundingClientRect();"
              "if (rect.x !== 12 || rect.y !== 24 || rect.width !== 180 || rect.height !== 64 ||"
              " rect.right !== 192 || rect.bottom !== 88 ||"
              " t.offsetWidth !== 180 || t.clientHeight !== 64 || t.offsetLeft !== 12)"
              " throw Error('rect');"
              "var ce1 = new CustomEvent('ping');"
              "var ce2 = new CustomEvent('ping', {});"
              "var ce3 = new CustomEvent('ping', { detail: { ok: 7 } });"
              "if (ce1.detail !== null || ce2.detail !== null || ce3.detail.ok !== 7)"
              " throw Error('CustomEvent');"
              "if (!Array.isArray(navigator.languages) || navigator.languages[0] !== 'en-US' ||"
              " !Object.isFrozen(navigator.languages))"
              " throw Error('languages');"
              "window.scrollTo(10, 40); window.scrollBy(5, 10);"
              "if (window.scrollX !== 15 || window.scrollY !== 50 ||"
              " window.pageXOffset !== 15 || window.pageYOffset !== 50)"
              " throw Error('scroll');"
              "window.__roCount = 0; window.__roW = 0; window.__ioCount = 0; window.__resizeEvents = 0;"
              "window.addEventListener('resize', function() { window.__resizeEvents++; });"
              "var ro = new ResizeObserver(function(entries) {"
              "  window.__roCount += entries.length;"
              "  window.__roW = entries[0].contentRect.width;"
              "});"
              "ro.observe(t);"
              "var io = new IntersectionObserver(function(entries) {"
              "  window.__ioCount += entries.length;"
              "  window.__ioHit = entries[0].isIntersecting;"
              "});"
              "io.observe(t);"
              "window.__rafTs = 0;"
              "var cId = requestAnimationFrame(function() { window.__rafCancelled = true; });"
              "cancelAnimationFrame(cId);"
              "requestAnimationFrame(function(ts) { window.__rafTs = ts; });"
              "navigator.clipboard.writeText('KestrelClip').then(function() {"
              "  return navigator.clipboard.readText();"
              "}).then(function(txt) { window.__clip = txt; });",
              "runtime.js", err, sizeof(err)) == 0,
              err[0] ? err : "geometry, scroll, CustomEvent, languages, observers, rAF & clipboard");

        CHECK(scroll_hook_calls == 2 && scroll_hook_x == 15.0 &&
              scroll_hook_y == 50.0 && jsdom_scroll_x(j) == 15.0 &&
              jsdom_scroll_y(j) == 50.0,
              "scrollTo/scrollBy invoke scroll_cb and sync C accessors");
        CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
              err[0] ? err : "observers, rAF and clipboard promises pump");

        jsdom_set_scroll(j, 30.0, 80.0);
        jsdom_notify_resize(j, 1280, 720, err, sizeof(err));

        CHECK(jsdom_eval(j,
              "if (window.__roCount < 2 || window.__roW !== 180)"
              " throw Error('ro: ' + window.__roCount);"
              "if (window.__ioCount < 1 || !window.__ioHit)"
              " throw Error('io');"
              "if (window.__resizeEvents !== 1 || window.innerWidth !== 1280 || window.innerHeight !== 720)"
              " throw Error('resize');"
              "if (window.scrollX !== 30 || window.scrollY !== 80)"
              " throw Error('jsdom_set_scroll');"
              "if (window.__rafCancelled || window.__rafTs <= 0)"
              " throw Error('rAF');"
              "if (window.__clip !== 'KestrelClip') throw Error('clipboard');",
              "runtime-after.js", err, sizeof(err)) == 0,
              err[0] ? err : "ResizeObserver, IntersectionObserver, resize, set_scroll, rAF and clipboard");
        CHECK(clip_write_calls == 1 && !strcmp(clip_hook_buf, "KestrelClip"),
              "clipboard hooks invoked");

        jsdom_free(j);
        dom_document_free(doc);
        test_box_target = 0;
    }
}

static int w8_fetch_calls;
static char w8_last_url[256];
static char w8_last_method[16];
static char w8_last_ct[128];
static char w8_last_body[2048];
static unsigned long w8_last_body_len;

static int w8_fetch_sink(void *user, const char *url, const char *method,
                         const void *body, unsigned long body_len,
                         const char *content_type, const char *accept,
                         const char *extra_headers,
                         const char *mode, const char *credentials,
                         const char *redirect,
                         struct jsdom_fetch_response *out,
                         char *err, unsigned long errsz)
{
    static const char ok_json[] = "{\"ok\":true}";
    unsigned long copy_n;
    (void)user; (void)accept; (void)extra_headers;
    (void)mode; (void)credentials; (void)redirect; (void)err; (void)errsz;

    w8_fetch_calls++;
    snprintf(w8_last_url, sizeof(w8_last_url), "%s", url ? url : "");
    snprintf(w8_last_method, sizeof(w8_last_method), "%s", method ? method : "");
    snprintf(w8_last_ct, sizeof(w8_last_ct), "%s",
             content_type ? content_type : "");
    w8_last_body_len = body_len;
    copy_n = body_len < sizeof(w8_last_body) - 1
        ? body_len : sizeof(w8_last_body) - 1;
    if (body && copy_n)
        memcpy(w8_last_body, body, copy_n);
    w8_last_body[copy_n] = 0;
    memset(out, 0, sizeof(*out));
    out->status = 200;
    out->status_text = copy_text("OK");
    out->url = copy_text(url ? url : "");
    out->content_type = copy_text("application/json");
    out->body = copy_text(ok_json);
    out->body_len = sizeof(ok_json) - 1;
    return (out->status_text && out->url && out->content_type && out->body)
        ? 0 : -1;
}

static void test_wave8b_features(void)
{
    static const char html[] =
        "<!doctype html><html><body>"
        "<button id='btn'>Go</button>"
        "<canvas id='c1' width='12' height='12'></canvas>"
        "<canvas id='c2' width='24' height='24'></canvas>"
        "<canvas id='c3' width='12' height='12'></canvas>"
        "</body></html>";
    struct dom_document *doc;
    struct jsdom_config cfg;
    struct jsdom *j;
    struct dom_node *c1, *c2, *c3;
    char err[256];
    uint32_t px;
    uint8_t al;

    w8_fetch_calls = 0;
    w8_last_url[0] = 0;
    w8_last_method[0] = 0;
    w8_last_ct[0] = 0;
    w8_last_body[0] = 0;
    w8_last_body_len = 0;

    doc = html_parse_document(html, sizeof(html) - 1);
    CHECK(doc != 0, "w8b document parses");
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = "https://w8b.example/app";
    cfg.fetch = w8_fetch_sink;
    j = jsdom_new(doc, &cfg);
    CHECK(j != 0, "w8b jsdom binds");

    /* 1. Web Crypto in jsdom (TypedArrays, UUID, subtle.digest) */
    CHECK(jsdom_eval(j,
          "var taTypes = [new Int8Array(4), new Uint8ClampedArray(4), "
          "  new Int16Array(2), new Uint16Array(2), new Int32Array(1), new Uint32Array(1)];"
          "for (var ti = 0; ti < taTypes.length; ti++) {"
          "  if (crypto.getRandomValues(taTypes[ti]) !== taTypes[ti]) throw Error('ta');"
          "}"
          "var badF = 0;"
          "try{crypto.getRandomValues(new Float32Array(1));}catch(e){if(e instanceof TypeError)badF++;}"
          "try{crypto.getRandomValues(new Float64Array(1));}catch(e){if(e instanceof TypeError)badF++;}"
          "try{crypto.getRandomValues(new DataView(new ArrayBuffer(4)));}catch(e){if(e instanceof TypeError)badF++;}"
          "try{crypto.getRandomValues(new Uint8Array(65537));}catch(e){if(e instanceof RangeError)badF++;}"
          "if(badF!==4) throw Error('badF='+badF);"
          "var u = crypto.randomUUID();"
          "if(!/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(u))"
          "  throw Error('uuid='+u);"
          "function toHex(ab){return Array.from(new Uint8Array(ab),x=>(x<16?'0':'')+x.toString(16)).join('');}"
          "Promise.all(["
          "  crypto.subtle.digest('SHA-1', new Uint8ClampedArray([97,98,99])),"
          "  crypto.subtle.digest({name:'sha-256'}, new DataView(new Uint8Array([0,97,98,99,0]).buffer,1,3)),"
          "  crypto.subtle.digest('sha384', new TextEncoder().encode('abc')),"
          "  crypto.subtle.digest('SHA-512', new TextEncoder().encode('abc'))"
          "]).then(ds=>{"
          "  var ok = toHex(ds[0])==='a9993e364706816aba3e25717850c26c9cd0d89d' &&"
          "    toHex(ds[1])==='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad' &&"
          "    ds[2].byteLength===48 && ds[3].byteLength===64;"
          "  document.body.setAttribute('data-crypto', ok?'ok':'bad');"
          "});"
          "crypto.subtle.digest('MD5', new Uint8Array(1)).then("
          "  ()=>document.body.setAttribute('data-crypto-err','no'),"
          "  e=>document.body.setAttribute('data-crypto-err', e.name));",
          "w8b-crypto.js", err, sizeof(err)) == 0,
          err[0] ? err : "w8b Web Crypto TypedArrays + UUID + digest");
    CHECK(jsdom_pump(j, err, sizeof(err)) >= 0,
          err[0] ? err : "w8b crypto promise pump");
    CHECK(dom_get_attr(doc->body, "data-crypto") &&
          !strcmp(dom_get_attr(doc->body, "data-crypto"), "ok"),
          "w8b crypto.subtle.digest settles SHA-1/256/384/512");
    CHECK(dom_get_attr(doc->body, "data-crypto-err") &&
          !strcmp(dom_get_attr(doc->body, "data-crypto-err"), "NotSupportedError"),
          "w8b crypto.subtle.digest rejects MD5 with NotSupportedError");

    /* 2. AbortController / AbortSignal DOM + fetch cancellation */
    CHECK(jsdom_eval(j,
          "var preCtrl = new AbortController();"
          "if(!(preCtrl.signal instanceof EventTarget)) throw Error('EventTarget');"
          "var evType = '', evInst = false;"
          "preCtrl.signal.addEventListener('abort', e=>{ evType=e.type; evInst=(e instanceof Event); });"
          "preCtrl.abort();"
          "if(evType!=='abort' || !evInst || preCtrl.signal.reason.name!=='AbortError')"
          "  throw Error('pre abort event');"
          "fetch('/never-pre', { signal: preCtrl.signal }).then("
          "  ()=>document.body.setAttribute('data-ab-pre','resolved'),"
          "  e=>document.body.setAttribute('data-ab-pre', e.name));"
          "var midCtrl = new AbortController();"
          "fetch('/never-mid', { signal: midCtrl.signal }).then("
          "  ()=>document.body.setAttribute('data-ab-mid','resolved'),"
          "  e=>document.body.setAttribute('data-ab-mid', String(e)));"
          "midCtrl.abort('cancelled-before-pump');"
          "var btn = document.getElementById('btn');"
          "var btnCtrl = new AbortController(), btnHits = 0;"
          "btn.addEventListener('click', ()=>{ btnHits++; }, { signal: btnCtrl.signal });"
          "btn.dispatchEvent(new Event('click'));"
          "btnCtrl.abort();"
          "btn.dispatchEvent(new Event('click'));"
          "if(btnHits!==1) throw Error('btnHits='+btnHits);"
          "var toSig = AbortSignal.timeout(0);"
          "toSig.addEventListener('abort', ()=>document.body.setAttribute('data-ab-to', toSig.reason.name));",
          "w8b-abort.js", err, sizeof(err)) == 0,
          err[0] ? err : "w8b AbortController/Signal DOM & fetch cancellation");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "w8b abort pump");
    CHECK(w8_fetch_calls == 0,
          "w8b pre-aborted & mid-aborted fetch never call host fetch");
    CHECK(dom_get_attr(doc->body, "data-ab-pre") &&
          !strcmp(dom_get_attr(doc->body, "data-ab-pre"), "AbortError"),
          "w8b pre-aborted fetch rejects with AbortError");
    CHECK(dom_get_attr(doc->body, "data-ab-mid") &&
          !strcmp(dom_get_attr(doc->body, "data-ab-mid"), "cancelled-before-pump"),
          "w8b mid-aborted fetch rejects with custom abort reason");
    CHECK(dom_get_attr(doc->body, "data-ab-to") &&
          !strcmp(dom_get_attr(doc->body, "data-ab-to"), "TimeoutError"),
          "w8b AbortSignal.timeout(0) fires TimeoutError");

    /* 3. Blob / File / FormData / fetch(POST, FormData & URLSearchParams) */
    CHECK(jsdom_eval(j,
          "var f = new File(['AB', new Uint16Array([0x4443])], 'a.bin', {type:'Application/Octet-Stream'});"
          "var sl = f.slice(1, 3, 'Text/Plain');"
          "var bMixed = new Blob([f, new Blob(['!']), new DataView(new Uint8Array([63]).buffer)], {type:'Text/Plain'});"
          "if(!(f instanceof Blob) || !(sl instanceof Blob) || (sl instanceof File) ||"
          "   f.size!==4 || sl.size!==2 || bMixed.size!==6)"
          "  throw Error('File/Blob mismatch');"
          "bMixed.text().then(t=>document.body.setAttribute('data-bmix', t));"
          "var fd = new FormData();"
          "fd.append('field', 'hello');"
          "fd.append('up', f);"
          "var iterKeys = []; for (var p of fd) iterKeys.push(p[0]);"
          "if(iterKeys.join(',')!=='field,up') throw Error('fd iter');"
          "fetch('/submit-fd', { method:'POST', body: fd }).then(r=>r.json()).then(d=>{"
          "  document.body.setAttribute('data-fd-fetch', d.ok ? 'ok' : 'bad');"
          "});",
          "w8b-formdata-fetch.js", err, sizeof(err)) == 0,
          err[0] ? err : "w8b Blob/File inheritance & fetch(FormData) POST");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "w8b fetch(FormData) pump");
    CHECK(w8_fetch_calls == 1 &&
          !strcmp(w8_last_method, "POST") &&
          !strncmp(w8_last_ct, "multipart/form-data; boundary=", 30) &&
          strstr(w8_last_body, "name=\"field\"") &&
          strstr(w8_last_body, "hello") &&
          strstr(w8_last_body, "name=\"up\"; filename=\"a.bin\"") &&
          strstr(w8_last_body, "ABCD"),
          "w8b host fetch receives multipart FormData POST body & header");
    CHECK(dom_get_attr(doc->body, "data-bmix") &&
          !strcmp(dom_get_attr(doc->body, "data-bmix"), "ABCD!?") &&
          dom_get_attr(doc->body, "data-fd-fetch") &&
          !strcmp(dom_get_attr(doc->body, "data-fd-fetch"), "ok"),
          "w8b Blob reads File+DataView & fetch(FormData) resolves");

    /* Verify URLSearchParams POST body serialization via fetch */
    CHECK(jsdom_eval(j,
          "fetch('/submit-urlenc', { method:'POST', body: new URLSearchParams({k:'v a'}) });",
          "w8b-urlenc.js", err, sizeof(err)) == 0,
          err[0] ? err : "w8b fetch(URLSearchParams) queues");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "w8b fetch(URLSearchParams) pump");
    CHECK(w8_fetch_calls == 2 &&
          !strcmp(w8_last_ct, "application/x-www-form-urlencoded;charset=UTF-8") &&
          !strcmp(w8_last_body, "k=v+a"),
          "w8b fetch(URLSearchParams) sends form-urlencoded body");

    /* 4. ImageData constructor, Uint8ClampedArray & CanvasGradient */
    CHECK(jsdom_eval(j,
          "var im0 = new ImageData(4, 3);"
          "if(!(im0 instanceof ImageData) || im0.width!==4 || im0.height!==3 ||"
          "   !(im0.data instanceof Uint8ClampedArray) || im0.data.length!==48)"
          "  throw Error('ImageData(w,h)');"
          "im0.data[0] = 300; im0.data[1] = -9;"
          "if(im0.data[0]!==255 || im0.data[1]!==0) throw Error('clamped');"
          "var rawCl = new Uint8ClampedArray([10,20,30,255, 200,100,50,255]);"
          "var im1 = new ImageData(rawCl, 2);"
          "if(im1.width!==2 || im1.height!==1 || im1.data!==rawCl) throw Error('ImageData(arr,w)');"
          "var im2 = new ImageData(rawCl, 2, 1);"
          "if(im2.height!==1) throw Error('ImageData(arr,w,h)');"
          "var errCount = 0;"
          "try{new ImageData(new Uint8Array(8), 2);}catch(e){if(e instanceof TypeError)errCount++;}"
          "try{new ImageData(new Uint8ClampedArray(5), 1);}catch(e){if(e.name==='InvalidStateError')errCount++;}"
          "try{new ImageData(rawCl, 3);}catch(e){if(e.name==='IndexSizeError')errCount++;}"
          "try{new ImageData(0, 4);}catch(e){if(e.name==='IndexSizeError')errCount++;}"
          "try{new CanvasGradient();}catch(e){if(e instanceof TypeError)errCount++;}"
          "if(errCount!==5) throw Error('im errs='+errCount);"
          "var ctx1 = document.getElementById('c1').getContext('2d');"
          "if(!(ctx1.createImageData(2,2).data instanceof Uint8ClampedArray))"
          "  throw Error('createImageData Uint8ClampedArray');"
          "ctx1.fillStyle = '#010203'; ctx1.fillRect(0, 0, 12, 12);"
          "if(!(ctx1.getImageData(0,0,2,2).data instanceof Uint8ClampedArray))"
          "  throw Error('getImageData Uint8ClampedArray');"
          "ctx1.putImageData(im1, 2, 2);"
          "ctx1.putImageData(im1, 4, 4, 1, 0, 1, 1);",
          "w8b-imagedata.js", err, sizeof(err)) == 0,
          err[0] ? err : "w8b ImageData constructor, clamping, dirty-rect putImageData");
    c1 = dom_get_element_by_id(doc, "c1");
    CHECK(c1 && c1->canvas && c1->canvas->px &&
          c1->canvas->px[2 * 12 + 2] == 0x0a141eu &&
          c1->canvas->px[2 * 12 + 3] == 0xc86432u,
          "w8b putImageData copies RGBA pixel bytes via Uint8ClampedArray");
    CHECK(c1 && c1->canvas &&
          c1->canvas->px[4 * 12 + 4] == 0x010203u &&
          c1->canvas->px[4 * 12 + 5] == 0xc86432u,
          "w8b putImageData dirty-rect only modifies dirty slice pixel");

    /* Linear & Radial Gradients + save/restore + strokeStyle + errors */
    CHECK(jsdom_eval(j,
          "var ctx1 = document.getElementById('c1').getContext('2d');"
          "var lg = ctx1.createLinearGradient(0, 0, 10, 0);"
          "if(!(lg instanceof CanvasGradient)) throw Error('CanvasGradient');"
          "lg.addColorStop(0, '#ff0000');"
          "lg.addColorStop(1, '#0000ff');"
          "var gErr = 0;"
          "try{ctx1.createRadialGradient(0,0,-1,0,0,5);}catch(e){if(e.name==='IndexSizeError')gErr++;}"
          "try{lg.addColorStop(-0.1,'#000');}catch(e){if(e.name==='IndexSizeError')gErr++;}"
          "try{lg.addColorStop(1.1,'#000');}catch(e){if(e.name==='IndexSizeError')gErr++;}"
          "try{lg.addColorStop(0.5,'notacolor');}catch(e){if(e.name==='SyntaxError')gErr++;}"
          "if(gErr!==4) throw Error('gErr='+gErr);"
          "ctx1.fillStyle = lg;"
          "if(ctx1.fillStyle !== lg) throw Error('fillStyle get');"
          "ctx1.save();"
          "ctx1.fillStyle = '#00ff00';"
          "ctx1.fillRect(0, 8, 2, 2);"
          "ctx1.restore();"
          "if(ctx1.fillStyle !== lg) throw Error('restore fillStyle');"
          "ctx1.fillRect(0, 0, 10, 2);"
          "ctx1.strokeStyle = lg;"
          "ctx1.lineWidth = 2;"
          "ctx1.beginPath(); ctx1.moveTo(0, 5); ctx1.lineTo(10, 5); ctx1.stroke();"
          "var ctx2 = document.getElementById('c2').getContext('2d');"
          "var rg = ctx2.createRadialGradient(12, 12, 0, 12, 12, 10);"
          "rg.addColorStop(0, '#ffffff');"
          "rg.addColorStop(1, '#000000');"
          "ctx2.fillStyle = rg;"
          "ctx2.fillRect(0, 0, 24, 24);"
          "var ctx3 = document.getElementById('c3').getContext('2d');"
          "var tg = ctx3.createLinearGradient(0, 0, 6, 0);"
          "tg.addColorStop(0, '#00ff00'); tg.addColorStop(1, '#0000ff');"
          "ctx3.globalAlpha = 0.5;"
          "ctx3.translate(4, 0);"
          "ctx3.fillStyle = tg;"
          "ctx3.fillRect(0, 0, 6, 4);",
          "w8b-gradients.js", err, sizeof(err)) == 0,
          err[0] ? err : "w8b linear & radial CanvasGradient rendering + save/restore");

    c1 = dom_get_element_by_id(doc, "c1");
    CHECK(c1 && c1->canvas &&
          ((c1->canvas->px[0] >> 16) & 0xffu) > 220u &&
          (c1->canvas->px[0] & 0xffu) < 35u,
          "w8b linear gradient left stop is red");
    px = c1 && c1->canvas ? c1->canvas->px[5] : 0u;
    CHECK(c1 && c1->canvas &&
          ((px >> 16) & 0xffu) > 90u && ((px >> 16) & 0xffu) < 170u &&
          (px & 0xffu) > 90u && (px & 0xffu) < 170u,
          "w8b linear gradient midpoint interpolates red->blue");
    px = c1 && c1->canvas ? c1->canvas->px[9] : 0u;
    CHECK(c1 && c1->canvas &&
          (px & 0xffu) > 220u && ((px >> 16) & 0xffu) < 35u,
          "w8b linear gradient right stop is blue after restore()");
    CHECK(c1 && c1->canvas && c1->canvas->px[8 * 12] == 0x00ff00u,
          "w8b solid fill inside save/restore remains independent");
    CHECK(c1 && c1->canvas &&
          ((c1->canvas->px[5 * 12] >> 16) & 0xffu) > 220u &&
          (c1->canvas->px[5 * 12 + 9] & 0xffu) > 220u,
          "w8b strokeStyle gradient interpolates across path stroke");

    c2 = dom_get_element_by_id(doc, "c2");
    px = c2 && c2->canvas ? c2->canvas->px[12 * 24 + 12] : 0u;
    CHECK(c2 && c2->canvas &&
          ((px >> 16) & 0xffu) > 225u &&
          ((px >> 8) & 0xffu) > 225u &&
          (px & 0xffu) > 225u,
          "w8b radial gradient center stop is white");
    px = c2 && c2->canvas ? c2->canvas->px[12 * 24 + 2] : 0u;
    CHECK(c2 && c2->canvas &&
          ((px >> 16) & 0xffu) < 25u &&
          ((px >> 8) & 0xffu) < 25u &&
          (px & 0xffu) < 25u,
          "w8b radial gradient outer stop is dark");

    c3 = dom_get_element_by_id(doc, "c3");
    px = c3 && c3->canvas ? c3->canvas->px[4] : 0u;
    al = c3 && c3->canvas ? c3->canvas->alpha[4] : 0u;
    CHECK(c3 && c3->canvas &&
          ((px >> 8) & 0xffu) > 210u && al >= 120u && al <= 135u,
          "w8b translated gradient + globalAlpha scales alpha and shifts stops");

    jsdom_free(j);
    dom_document_free(doc);
}

/* Deterministic in-memory WebSocket echo server used through the jsdom
 * websocket transport injection point. Client frames are masked; the mock
 * validates and unmasks them, then queues an unmasked server echo. */
struct ws_mock_transport {
    unsigned char inbuf[8192];
    unsigned long inlen;
    unsigned long inpos;
    unsigned char outbuf[8192];
    unsigned long outlen;
    unsigned int echoed_frames;
};

static int ws_out_has(const struct ws_mock_transport *m,
                      const char *needle)
{
    unsigned long n = strlen(needle);
    unsigned long i;

    if (!m || n > m->outlen)
        return 0;
    for (i = 0; i + n <= m->outlen; i++)
        if (!memcmp(m->outbuf + i, needle, n))
            return 1;
    return 0;
}

static int ws_mock_read(void *user, void *buf, int len)
{
    struct ws_mock_transport *m = (struct ws_mock_transport *)user;
    unsigned long avail = m->inlen - m->inpos;

    if (!avail)
        return WS_E_WOULDBLOCK;
    if ((unsigned long)len > avail)
        len = (int)avail;
    memcpy(buf, m->inbuf + m->inpos, (unsigned long)len);
    m->inpos += (unsigned long)len;
    return len;
}

static void ws_mock_server_frame(struct ws_mock_transport *m, int opcode,
                                 const void *payload, unsigned long len)
{
    unsigned char frame[1024];
    unsigned long frame_len = 0;

    if (len > 512)
        return;
    if (ws_frame_build(frame, sizeof(frame), opcode, 1, payload, len, 0,
                       &frame_len) != WS_OK)
        return;
    if (m->inlen + frame_len <= sizeof(m->inbuf)) {
        memcpy(m->inbuf + m->inlen, frame, frame_len);
        m->inlen += frame_len;
        m->echoed_frames++;
    }
}

static int ws_mock_write(void *user, const void *buf, int len)
{
    struct ws_mock_transport *m = (struct ws_mock_transport *)user;
    struct ws_frame_info info;
    unsigned char payload[1024];
    const unsigned char *wire = (const unsigned char *)buf;

    if (m->outlen + (unsigned long)len <= sizeof(m->outbuf)) {
        memcpy(m->outbuf + m->outlen, buf, (unsigned long)len);
        m->outlen += (unsigned long)len;
    }
    /* HTTP starts with 'G'; client data frames start with FIN set. The test
     * payloads are small enough that every frame is written in one chunk. */
    if (len >= 2 && (wire[0] & 0x80) &&
        (wire[0] & 15) != 0 && (wire[0] & 15) <= 10 &&
        ws_frame_parse_header(wire, (unsigned long)len, &info) == WS_OK &&
        info.masked && info.header_len + info.payload_len <= (uint64_t)len &&
        info.payload_len <= sizeof(payload)) {
        memcpy(payload, wire + info.header_len,
               (unsigned long)info.payload_len);
        ws_frame_apply_mask(payload, (unsigned long)info.payload_len,
                            info.mask);
        if (info.opcode == WS_OP_TEXT || info.opcode == WS_OP_BINARY ||
            info.opcode == WS_OP_CLOSE)
            ws_mock_server_frame(m, info.opcode, payload,
                                 (unsigned long)info.payload_len);
    }
    return len;
}

static int ws_mock_timeout(void *user, int ms)
{
    (void)user;
    (void)ms;
    return 0;
}

static void ws_mock_close(void *user)
{
    (void)user;
}

static int ws_mock_open(void *user, const char *host, int port, int secure,
                        struct ws_transport *out, char *err,
                        unsigned long errsz)
{
    struct ws_mock_transport *m = (struct ws_mock_transport *)user;

    (void)port; (void)secure; (void)err; (void)errsz;
    if (!host || strcmp(host, "ws.example.test"))
        return WS_E_DNS;
    memset(out, 0, sizeof(*out));
    out->ctx = m;
    out->read = ws_mock_read;
    out->write = ws_mock_write;
    out->set_timeout = ws_mock_timeout;
    out->close = ws_mock_close;
    return WS_OK;
}

static int ws_mock_random(void *user, uint8_t *out, unsigned long len)
{
    unsigned long i;

    (void)user;
    for (i = 0; i < len; i++)
        out[i] = (uint8_t)(i * 17 + 3);
    return 0;
}

static void ws_mock_handshake(struct ws_mock_transport *m)
{
    /* ws_mock_random produces client key AxQlNkdYaXqLnK2+z+DxAg==. */
    static const char response[] =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: 0dUxmzmR6DcB2mK90oFaPbhS9rE=\r\n"
        "Sec-WebSocket-Protocol: chat\r\n"
        "\r\n";

    memset(m, 0, sizeof(*m));
    memcpy(m->inbuf, response, sizeof(response) - 1);
    m->inlen = sizeof(response) - 1;
}

static struct jsdom *ws_test_dom(struct dom_document **doc_out,
                                 struct ws_mock_transport *mock,
                                 const char *url)
{
    static const char html[] = "<!doctype html><html><body></body></html>";
    struct jsdom_config cfg;
    struct ws_open_config ws;
    struct dom_document *doc;
    struct jsdom *j;

    doc = html_parse_document(html, sizeof(html) - 1);
    if (!doc)
        return 0;
    ws_mock_handshake(mock);
    ws_open_config_default(&ws);
    ws.open = ws_mock_open;
    ws.user = mock;
    ws.random = ws_mock_random;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = url;
    cfg.websocket = &ws;
    j = jsdom_new(doc, &cfg);
    if (!j) {
        dom_document_free(doc);
        return 0;
    }
    *doc_out = doc;
    return j;
}

static void test_websocket_features(void)
{
    struct ws_mock_transport mock;
    struct dom_document *doc = 0;
    struct jsdom *j;
    char err[256];
    const char *v;

    j = ws_test_dom(&doc, &mock, "https://example.test/ws-text");
    CHECK(j != 0, "WebSocket text jsdom created");
    if (!j)
        return;
    CHECK(jsdom_eval(j,
          "var ws=new WebSocket('ws://ws.example.test/socket','chat');"
          "window.wslog=[];"
          "if(!(ws instanceof WebSocket) || !(ws instanceof EventTarget))"
          " throw Error('WebSocket prototype chain');"
          "if(ws.readyState!==WebSocket.CONNECTING || ws.readyState!==0)"
          " throw Error('constructor readyState');"
          "if(ws.url!=='ws://ws.example.test/socket' || ws.protocol!=='' ||"
          " ws.bufferedAmount!==0 || ws.binaryType!=='blob' || ws.extensions!=='' || ws.OPEN!==1 || ws.CLOSED!==3)"
          " throw Error('initial WebSocket properties');"
          "var early=false; try{ws.send('early');}catch(e){early=true;}"
          "if(!early) throw Error('send before open accepted');"
          "var badclose=false; try{ws.close(1005);}catch(e){badclose=true;}"
          "if(!badclose) throw Error('reserved close code accepted');"
          "var badreason=false;"
          "try{ws.close(1000,new Array(125).join('x'));}catch(e){badreason=true;}"
          "if(!badreason) throw Error('long close reason accepted');"
          "ws.onopen=function(ev){"
          " wslog.push('open:'+ws.readyState+':'+ws.protocol+':'+ev.type);"
          " ws.send('hello');"
          "};"
          "ws.onmessage=function(ev){"
          " wslog.push('message:'+ws.readyState+':'+ev.data+':'+(typeof ev.data));"
          " ws.close(1000,'done');"
          "};"
          "ws.onerror=function(){wslog.push('error');};"
          "ws.onclose=function(ev){"
          " wslog.push('close:'+ws.readyState+':'+ev.code+':'+ev.reason+':'+ev.wasClean);"
          " document.body.setAttribute('data-ws-events',wslog.join('|'));"
          "};"
          "if(wslog.length!==0) throw Error('open fired synchronously');",
          "websocket-text.js", err, sizeof(err)) == 0,
          err[0] ? err : "WebSocket constructor and validation");
    CHECK(!dom_get_attr(doc->body, "data-ws-events"),
          "WebSocket events wait for jsdom_pump checkpoint");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "WebSocket pump progresses connection");
    v = dom_get_attr(doc->body, "data-ws-events");
    CHECK(v != 0, "WebSocket close handler serialized events");
    CHECK(v && strstr(v, "open:1:chat:open") != 0,
          "WebSocket open event, OPEN readyState and selected protocol");
    CHECK(v && strstr(v, "message:1:hello:string") != 0,
          "WebSocket echo text message event data");
    CHECK(v && strstr(v, "close:3:1000:done:true") != 0,
          "WebSocket close metadata and clean handshake");
    CHECK(v && strstr(v, "open:1:chat:open|message:1:hello:string|close:3:1000:done:true") != 0,
          "WebSocket event order open-message-close");
    CHECK(mock.echoed_frames >= 2,
          "mock server echoed text and close frames");
    CHECK(ws_out_has(&mock, "Sec-WebSocket-Key: AxQlNkdYaXqLnK2+z+DxAg=="),
          "WebSocket client sent deterministic upgrade key");
    CHECK(ws_out_has(&mock, "Sec-WebSocket-Protocol: chat"),
          "WebSocket client offered subprotocol");
    CHECK(ws_out_has(&mock, "Origin: https://example.test"),
          "WebSocket client sends page Origin");
    err[0] = 0;
    CHECK(jsdom_eval(j,
          "try{"
          " var abortws=new WebSocket('ws://example.test/chat');"
          " window.abortlog=[];"
          " abortws.onerror=function(){window.abortlog.push('error'+abortws.readyState);};"
          " abortws.onclose=function(ev){window.abortlog.push('close'+abortws.readyState+':'+ev.code+':'+ev.wasClean);"
          "  document.body.setAttribute('data-ws-connect-close',window.abortlog.join('|'));};"
          " abortws.close();"
          " if(abortws.readyState!==2)throw Error('closing state');"
          "}catch(e){document.body.setAttribute('data-ws-connect-close','throw:'+e.message);}",
          "websocket-connect-close.js", err, sizeof(err)) == JS_OK,
          "WebSocket close while CONNECTING evaluates");
    CHECK(jsdom_pump(j, err, sizeof(err)) >= 0,
          "WebSocket close-while-connecting pump");
    v = dom_get_attr(doc->body, "data-ws-connect-close");
    CHECK(v && !strcmp(v, "error2|close3:1006:false"),
          "WebSocket close while CONNECTING fails asynchronously");
    jsdom_free(j);
    dom_document_free(doc);

    j = ws_test_dom(&doc, &mock, "https://example.test/ws-binary");
    CHECK(j != 0, "WebSocket binary jsdom created");
    if (!j)
        return;
    CHECK(jsdom_eval(j,
          "var ws=new WebSocket('ws://ws.example.test/binary','chat');"
          "window.binlog=[];"
          "ws.onopen=function(){"
          " ws.binaryType='arraybuffer';"
          " var bytes=new Uint8Array(3); bytes[0]=1; bytes[1]=2; bytes[2]=3;"
          " ws.send(bytes.buffer);"
          "};"
          "ws.onmessage=function(ev){"
          " if(ev.data instanceof ArrayBuffer){"
          "  var view=new Uint8Array(ev.data);"
          "  binlog.push('ab:'+ev.data.byteLength+':'+view[0]+','+view[1]+','+view[2]);"
          "  ws.binaryType='blob';"
          "  var bytes=new Uint8Array(3); bytes[0]=4; bytes[1]=5; bytes[2]=6;"
          "  ws.send(bytes.buffer);"
          " } else if(ev.data instanceof Blob){"
          "  binlog.push('blob:'+ev.data.size+':'+ev.data.type);"
          "  ws.close();"
          " } else throw Error('binary message type');"
          "};"
          "ws.onclose=function(ev){"
          " document.body.setAttribute('data-ws-binary',binlog.join('|')+':ready'+ws.readyState+':code'+ev.code);"
          "};",
          "websocket-binary.js", err, sizeof(err)) == 0,
          err[0] ? err : "WebSocket binary constructor");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "WebSocket binary pump");
    v = dom_get_attr(doc->body, "data-ws-binary");
    CHECK(v && strstr(v, "ab:3:1,2,3") != 0,
          "WebSocket binary echo honors ArrayBuffer binaryType");
    CHECK(v && strstr(v, "blob:3:") != 0,
          "WebSocket binaryType blob produces Blob");
    CHECK(v && strstr(v, ":ready3:code1005") != 0,
          "WebSocket close event observes CLOSED state and no-status code");
    CHECK(mock.echoed_frames >= 3,
          "mock server echoed two binary frames and close");
    jsdom_free(j);
    dom_document_free(doc);
}

int main(void)
{
    static const char html[] =
        "<!doctype html><html><head><title>Before</title></head><body>"
        "<main id=app><p class='note old'>hello</p>"
        "<button id=go onclick=\"this.classList.add('inline')\">Go</button>"
        "</main></body></html>";
    static const char script[] =
        "var p = document.querySelector('main .note');"
        "if (!p || p.tagName !== 'P') throw new Error('query failed');"
        "p.textContent = 'changed';"
        "p.classList.remove('old');"
        "p.classList.add('ready');"
        "p.style.backgroundColor = '#123456';"
        "p.setAttribute('data-state', 'ok');"
        "var em = document.createElement('em');"
        "em.textContent = ' child';"
        "p.appendChild(em);"
        "document.title = 'After';"
        "var b = document.getElementById('go');"
        "b.addEventListener('click', function(e) {"
        "  if(e instanceof MouseEvent && e.isTrusted)"
        "    b.setAttribute('data-native-event','mouse');"
        "  p.textContent = p.textContent + '!';"
        "  console.log('clicked', p.textContent);"
        "});"
        "location.href = '/next?q=1';";
    struct dom_document *doc;
    struct jsdom_config cfg;
    struct jsdom *j;
    struct web_storage *local_store, *session_store;
    struct web_storage *roundtrip_store;
    char *storage_blob;
    unsigned long storage_blob_len;
    struct dom_node *p, *button;
    char err[256];
    char *text;
    unsigned long text_len;
    int allow;

    doc = html_parse_document(html, sizeof(html) - 1);
    CHECK(doc != 0 && !doc->oom, "parse fixture");
    if (!doc || doc->oom)
        return 1;

    memset(&cfg, 0, sizeof(cfg));
    local_store = web_storage_new(4096, 64);
    session_store = web_storage_new(4096, 64);
    CHECK(local_store != 0 && session_store != 0, "create storage services");
    cfg.url = "https://example.test/a/index.html";
    cfg.print = print_sink;
    cfg.fetch = fetch_sink;
    cfg.local_storage = local_store;
    cfg.session_storage = session_store;
    cfg.hardware_concurrency = 4;
    cfg.viewport_width = 800;
    cfg.viewport_height = 600;
    j = jsdom_new(doc, &cfg);
    CHECK(j != 0, "create binding");
    if (!j) {
        dom_document_free(doc);
        return 1;
    }

    err[0] = 0;
    CHECK(jsdom_eval(j, script, "fixture.js", err, sizeof(err)) == 0,
          err[0] ? err : "evaluate script");
    p = dom_find_tag(doc->body, "p");
    button = dom_get_element_by_id(doc, "go");
    CHECK(p != 0 && button != 0, "fixture nodes remain");
    CHECK(p && dom_has_class(p, "ready") && !dom_has_class(p, "old"),
          "classList mutations");
    CHECK(p && !strcmp(dom_get_attr(p, "data-state"), "ok"),
          "attribute mutation");
    CHECK(p && strstr(dom_get_attr(p, "style"), "background-color:#123456"),
          "style property mutation");
    CHECK(!strcmp(doc->title, "After"), "document title mutation");
    CHECK(jsdom_dirty(j), "dirty flag");
    CHECK(!strcmp(jsdom_pending_navigation(j),
                  "https://example.test/next?q=1"),
          "location resolution");
    jsdom_clear_navigation(j);
    CHECK(jsdom_eval(j,
          "if(location.href!=='https://example.test/a/index.html' ||"
          " location.origin!=='https://example.test' ||"
          " location.protocol!=='https:' ||"
          " location.host!=='example.test' ||"
          " location.hostname!=='example.test' || location.port!=='' ||"
          " location.pathname!=='/a/index.html' ||"
          " location.search!=='' || location.hash!=='' ||"
          " location.toString()!==location.href ||"
          " document.URL!==location.href ||"
          " document.documentURI!==location.href ||"
          " document.baseURI!==location.href || document.referrer!=='' ||"
          " document.characterSet!=='UTF-8' ||"
          " document.charset!=='UTF-8' ||"
          " document.inputEncoding!=='UTF-8' ||"
          " document.contentType!=='text/html' ||"
          " document.compatMode!=='CSS1Compat' ||"
          " document.hidden || document.visibilityState!=='visible' ||"
          " document.defaultView!==window)"
          " throw Error('document URL surface');",
          "location-shape.js", err, sizeof(err)) == 0,
          err[0] ? err : "Location and document URL component shape");
    CHECK(jsdom_eval(j, "location.search='?q=hello world';",
                     "location-search.js", err, sizeof(err)) == 0 &&
          jsdom_pending_navigation(j) &&
          !strcmp(jsdom_pending_navigation(j),
                  "https://example.test/a/index.html?q=hello%20world"),
          "Location search setter queues normalized navigation");
    jsdom_clear_navigation(j);
    CHECK(jsdom_eval(j, "location.pathname='/next/../final page';",
                     "location-path.js", err, sizeof(err)) == 0 &&
          jsdom_pending_navigation(j) &&
          !strcmp(jsdom_pending_navigation(j),
                  "https://example.test/final%20page"),
          "Location pathname setter encodes and normalizes");
    jsdom_clear_navigation(j);
    CHECK(jsdom_eval(j, "location.reload();",
                     "location-reload.js", err, sizeof(err)) == 0 &&
          jsdom_pending_navigation(j) &&
          !strcmp(jsdom_pending_navigation(j),
                  "https://example.test/a/index.html"),
          "Location reload queues the current document");
    jsdom_clear_navigation(j);
    CHECK(jsdom_eval(j,
          "if(history.length!==1 || history.state!==null ||"
          " history.scrollRestoration!=='auto')"
          " throw Error('history defaults');"
          "history.scrollRestoration='manual';"
          "var popCount=0;var popSteps='';"
          "addEventListener('popstate',function(event){"
          " popCount++;popSteps+=event.state.step;});"
          "history.pushState({step:1},'',"
          " '/route?x=1#one');"
          "history.replaceState({step:2},'', '#two');"
          "history.pushState({step:3},'', '#three');"
          "history.back();history.forward();"
          "var crossOriginBlocked=false;"
          "try{history.pushState({},'',"
          " 'https://other.test/');}catch(error){crossOriginBlocked=true;}"
          "if(history.length!==3 || history.state.step!==3 ||"
          " history.scrollRestoration!=='manual' ||"
          " location.pathname!=='/route' || location.search!=='?x=1' ||"
          " location.hash!=='#three' || popCount!==2 ||"
          " popSteps!=='23' || !crossOriginBlocked)"
          " throw Error('history traversal');",
          "history.js", err, sizeof(err)) == 0,
          err[0] ? err : "bounded same-document History traversal");
    CHECK(jsdom_document_url(j) &&
          !strcmp(jsdom_document_url(j),
                  "https://example.test/route?x=1#three"),
          "History updates the embedding document URL");
    CHECK(jsdom_eval(j, "history.go(0);",
                     "history-reload.js", err, sizeof(err)) == 0 &&
          jsdom_pending_navigation(j) &&
          !strcmp(jsdom_pending_navigation(j),
                  "https://example.test/route?x=1#three"),
          "history.go(0) queues a reload");
    jsdom_clear_navigation(j);

    jsdom_clear_dirty(j);
    err[0] = 0;
    allow = jsdom_dispatch(j, button, "click", err, sizeof(err));
    CHECK(allow == 1, "click default allowed");
    CHECK(dom_has_class(button, "inline"), "inline click handler");
    CHECK(dom_get_attr(button, "data-native-event") &&
          !strcmp(dom_get_attr(button, "data-native-event"), "mouse"),
          "host click dispatch uses trusted MouseEvent identity");
    text = dom_text_content(p, &text_len);
    CHECK(text && !strcmp(text, "changed child!"), "listener changed DOM");
    free(text);
    CHECK(strstr(console_text, "clicked changed child!") != 0,
          "console sink");
    CHECK(jsdom_dirty(j), "event mutation dirty");

    CHECK(jsdom_eval(j,
          "document.getElementById('go').addEventListener('submit',"
          "function(e){e.preventDefault();});",
          "cancel.js", err, sizeof(err)) == 0, "install cancelling listener");
    CHECK(jsdom_dispatch(j, button, "submit", err, sizeof(err)) == 0,
          "preventDefault cancels");

    CHECK(jsdom_eval(j,
          "var eventTarget=new EventTarget();"
          "var eventCalls=0;"
          "var removedEvent=()=>{eventCalls+=100;};"
          "var customListener=e=>{"
          " if(!(e instanceof Event) || !(e instanceof CustomEvent) ||"
          "    e.target!==eventTarget || e.currentTarget!==eventTarget ||"
          "    e.eventPhase!==2 || e.detail.answer!==42)"
          "   throw Error('custom event shape');"
          " eventCalls++;e.preventDefault();"
          "};"
          "eventTarget.addEventListener('ready',removedEvent);"
          "eventTarget.removeEventListener('ready',removedEvent);"
          "eventTarget.addEventListener('ready',customListener);"
          "eventTarget.addEventListener('ready',customListener);"
          "var customEvent=new CustomEvent('ready',{"
          " detail:{answer:42},cancelable:true});"
          "if(eventTarget.dispatchEvent(customEvent)!==false ||"
          " !customEvent.defaultPrevented || customEvent.currentTarget!==null ||"
          " customEvent.eventPhase!==0 || eventCalls!==1)"
          " throw Error('custom dispatch');"
          "var plainEvent=new Event('plain');plainEvent.preventDefault();"
          "if(plainEvent.defaultPrevented ||"
          " eventTarget.dispatchEvent(plainEvent)!==true)"
          " throw Error('noncancelable');"
          "var bubbleParent=document.createElement('div');"
          "var bubbleChild=document.createElement('button');"
          "bubbleParent.appendChild(bubbleChild);"
          "document.body.appendChild(bubbleParent);"
          "if(!(bubbleChild instanceof EventTarget))"
          " throw Error('EventTarget prototype');"
          "var bubbleOrder='';"
          "bubbleChild.addEventListener('kestrel',e=>{"
          " bubbleOrder+='child';"
          " var nested=false;"
          " try{bubbleChild.dispatchEvent(e);}catch(error){nested=true;}"
          " if(!nested) throw Error('reentrant dispatch');"
          "});"
          "bubbleParent.addEventListener('kestrel',e=>{"
          " bubbleOrder+='-parent';"
          " if(e.eventPhase!==3 || e.target!==bubbleChild ||"
          "    e.currentTarget!==bubbleParent) throw Error('bubble state');"
          "});"
          "if(!bubbleChild.dispatchEvent(new Event('kestrel',{bubbles:true}))"
          " || bubbleOrder!=='child-parent') throw Error('bubbling');"
          "var stoppedParent=0;"
          "bubbleParent.addEventListener('stopped',()=>stoppedParent++);"
          "bubbleChild.addEventListener('stopped',e=>e.stopPropagation());"
          "var stoppedEvent=new Event('stopped',"
          " {bubbles:true,cancelable:true});"
          "if(!bubbleChild.dispatchEvent(stoppedEvent) ||"
          " stoppedEvent.defaultPrevented || stoppedParent!==0)"
          " throw Error('propagation versus cancellation');"
          "var immediate=0;"
          "eventTarget.addEventListener('immediate',e=>{"
          " immediate++;e.stopImmediatePropagation();"
          "});"
          "eventTarget.addEventListener('immediate',()=>immediate++);"
          "eventTarget.dispatchEvent(new Event('immediate'));"
          "if(immediate!==1) throw Error('immediate propagation');",
          "event-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "EventTarget, CustomEvent, and propagation");

    CHECK(jsdom_eval(j,
          "var optionRoot=document.createElement('div');"
          "var optionChild=document.createElement('button');"
          "optionRoot.appendChild(optionChild);"
          "document.body.appendChild(optionRoot);"
          "var optionOrder='';"
          "var observedEventPath=null;"
          "addEventListener('listener-options',function(e){"
          " if(e.eventPhase!==Event.CAPTURING_PHASE)"
          "  throw Error('window capture phase');"
          " optionOrder+='wc>';"
          "},{capture:true});"
          "document.addEventListener('listener-options',function(e){"
          " if(e.eventPhase!==Event.CAPTURING_PHASE)"
          "  throw Error('document capture phase');"
          " optionOrder+='dc>';"
          "},true);"
          "optionRoot.addEventListener('listener-options',function(){"
          " optionOrder+='rc>';},{capture:true});"
          "optionChild.addEventListener('listener-options',function(e){"
          " if(e.eventPhase!==Event.AT_TARGET)"
          "  throw Error('target capture phase');"
          " observedEventPath=e.composedPath();"
          " if(e.srcElement!==optionChild)"
          "  throw Error('srcElement alias');"
          " optionOrder+='tc>';},{capture:true});"
          "optionChild.addEventListener('listener-options',function(){"
          " optionOrder+='tb>';});"
          "optionRoot.addEventListener('listener-options',function(){"
          " optionOrder+='rb>';});"
          "document.addEventListener('listener-options',function(){"
          " optionOrder+='db>';});"
          "addEventListener('listener-options',function(){"
          " optionOrder+='wb';});"
          "var phaseEvent=new Event('listener-options',{bubbles:true});"
          "optionChild.dispatchEvent(phaseEvent);"
          "if(optionOrder!=='wc>dc>rc>tc>tb>rb>db>wb' ||"
          " observedEventPath[0]!==optionChild ||"
          " observedEventPath[1]!==optionRoot ||"
          " !observedEventPath.includes(document) ||"
          " observedEventPath[observedEventPath.length-1]!==window ||"
          " phaseEvent.composedPath().length!==0)"
          " throw Error('capture bubble order '+optionOrder);"
          "var onceCalls=0;"
          "optionChild.addEventListener('listener-once',function(){"
          " onceCalls++;"
          " optionChild.dispatchEvent(new Event('listener-once'));"
          "},{once:true});"
          "optionChild.dispatchEvent(new Event('listener-once'));"
          "optionChild.dispatchEvent(new Event('listener-once'));"
          "if(onceCalls!==1) throw Error('once reentrancy');"
          "var passiveEvent=new Event('listener-passive',{cancelable:true});"
          "optionChild.addEventListener('listener-passive',function(e){"
          " e.preventDefault();"
          "},{passive:true});"
          "if(!optionChild.dispatchEvent(passiveEvent) ||"
          " passiveEvent.defaultPrevented)"
          " throw Error('passive cancellation');"
          "var cancelBubbleParentCalls=0;"
          "optionRoot.addEventListener('cancel-bubble-alias',function(){"
          " cancelBubbleParentCalls++;});"
          "var cancelBubbleEvent=new Event('cancel-bubble-alias',"
          " {bubbles:true});"
          "optionChild.addEventListener('cancel-bubble-alias',function(e){"
          " e.cancelBubble=true;"
          " if(!e.cancelBubble) throw Error('cancelBubble getter');"
          "});"
          "optionChild.dispatchEvent(cancelBubbleEvent);"
          "if(cancelBubbleParentCalls!==0)"
          " throw Error('cancelBubble propagation');"
          "var returnValueEvent=new Event('return-value-alias',"
          " {cancelable:true});"
          "optionChild.addEventListener('return-value-alias',function(e){"
          " e.returnValue=false;"
          "});"
          "if(optionChild.dispatchEvent(returnValueEvent)!==false ||"
          " returnValueEvent.returnValue!==false)"
          " throw Error('returnValue cancellation');"
          "var linkedController=new AbortController();"
          "var linkedCalls=0;"
          "optionChild.addEventListener('listener-signal',function(){"
          " linkedCalls++;"
          "},{signal:linkedController.signal});"
          "linkedController.abort();"
          "optionChild.dispatchEvent(new Event('listener-signal'));"
          "optionChild.addEventListener('listener-signal',function(){"
          " linkedCalls+=10;"
          "},{signal:linkedController.signal});"
          "optionChild.dispatchEvent(new Event('listener-signal'));"
          "if(linkedCalls!==0) throw Error('signal removal');"
          "var objectCalls=0;"
          "var listenerObject={handleEvent:function(e){"
          " if(this!==listenerObject || e.currentTarget!==optionChild)"
          "  throw Error('handleEvent receiver');"
          " objectCalls++;"
          "}};"
          "optionChild.addEventListener('listener-object',listenerObject);"
          "optionChild.dispatchEvent(new Event('listener-object'));"
          "optionChild.removeEventListener('listener-object',listenerObject);"
          "optionChild.dispatchEvent(new Event('listener-object'));"
          "if(objectCalls!==1) throw Error('listener object removal');"
          "var dualCalls='';"
          "function dualListener(e){dualCalls+=e.eventPhase+';';}"
          "optionChild.addEventListener('listener-dual',dualListener,true);"
          "optionChild.addEventListener('listener-dual',dualListener,false);"
          "optionChild.removeEventListener('listener-dual',dualListener,true);"
          "optionChild.dispatchEvent(new Event('listener-dual'));"
          "if(dualCalls!=='2;') throw Error('capture-keyed removal');"
          "var detachedWindowCalls=0;"
          "addEventListener('listener-detached',function(){"
          " detachedWindowCalls++;},{capture:true});"
          "document.createElement('div').dispatchEvent("
          " new Event('listener-detached',{bubbles:true}));"
          "if(detachedWindowCalls!==0) throw Error('detached event path');"
          "var abortObjectCalls=0;"
          "var abortListenerObject={handleEvent:function(e){"
          " if(this!==abortListenerObject || e.type!=='abort')"
          "  throw Error('abort handleEvent receiver');"
          " abortObjectCalls++;"
          "}};"
          "var abortOptionOwner=new AbortController();"
          "var abortRemovalOwner=new AbortController();"
          "abortOptionOwner.signal.addEventListener('abort',"
          " abortListenerObject,{capture:true,"
          " signal:abortRemovalOwner.signal});"
          "abortRemovalOwner.abort();abortOptionOwner.abort();"
          "if(abortObjectCalls!==0)"
          " throw Error('AbortSignal linked removal');"
          "var abortKeptOwner=new AbortController();"
          "abortKeptOwner.signal.addEventListener('abort',"
          " abortListenerObject,true);"
          "abortKeptOwner.signal.removeEventListener('abort',"
          " abortListenerObject,false);"
          "abortKeptOwner.abort();"
          "if(abortObjectCalls!==1)"
          " throw Error('AbortSignal capture identity');",
          "event-listener-options.js", err, sizeof(err)) == 0,
          err[0] ? err :
          "capture, once, passive, signal, and listener-object options");

    CHECK(jsdom_eval(j,
          "var uiEvent=new UIEvent('scroll',{"
          " bubbles:true,view:window,detail:2});"
          "var mouseEvent=new MouseEvent('click',{"
          " bubbles:true,cancelable:true,clientX:12,clientY:34,"
          " pageX:15,pageY:37,button:1,buttons:4,ctrlKey:true,"
          " relatedTarget:document.body});"
          "var keyboardEvent=new KeyboardEvent('keydown',{"
          " key:'K',code:'KeyK',location:KeyboardEvent.DOM_KEY_LOCATION_LEFT,"
          " ctrlKey:true,shiftKey:true,repeat:true,isComposing:true,"
          " keyCode:75,charCode:0,which:75});"
          "var focusEvent=new FocusEvent('focusin',{"
          " bubbles:true,relatedTarget:document.body});"
          "var inputEvent=new InputEvent('beforeinput',{"
          " bubbles:true,cancelable:true,data:'x',"
          " inputType:'insertText',isComposing:true});"
          "var pointerEvent=new PointerEvent('pointerdown',{"
          " bubbles:true,clientX:8,clientY:9,pointerId:7,width:3,height:4,"
          " pressure:0.5,tiltX:10,tiltY:-10,twist:90,"
          " pointerType:'pen',isPrimary:true,buttons:1});"
          "if(!(uiEvent instanceof UIEvent) || !(uiEvent instanceof Event) ||"
          " uiEvent.view!==window || uiEvent.detail!==2 || !uiEvent.bubbles ||"
          " !(mouseEvent instanceof MouseEvent) ||"
          " !(mouseEvent instanceof UIEvent) ||"
          " !(mouseEvent instanceof Event) ||"
          " mouseEvent.clientX!==12 || mouseEvent.clientY!==34 ||"
          " mouseEvent.pageX!==15 || mouseEvent.pageY!==37 ||"
          " mouseEvent.button!==1 || mouseEvent.buttons!==4 ||"
          " mouseEvent.relatedTarget!==document.body ||"
          " !mouseEvent.getModifierState('Control') ||"
          " mouseEvent.getModifierState('Shift') ||"
          " !(keyboardEvent instanceof KeyboardEvent) ||"
          " !(keyboardEvent instanceof UIEvent) ||"
          " keyboardEvent.key!=='K' || keyboardEvent.code!=='KeyK' ||"
          " keyboardEvent.location!==1 || !keyboardEvent.repeat ||"
          " !keyboardEvent.isComposing || keyboardEvent.keyCode!==75 ||"
          " keyboardEvent.which!==75 ||"
          " !keyboardEvent.getModifierState('Control') ||"
          " !keyboardEvent.getModifierState('Shift') ||"
          " keyboardEvent.getModifierState('CapsLock') ||"
          " !(focusEvent instanceof FocusEvent) ||"
          " focusEvent.relatedTarget!==document.body ||"
          " !(inputEvent instanceof InputEvent) || inputEvent.data!=='x' ||"
          " inputEvent.inputType!=='insertText' || !inputEvent.isComposing ||"
          " inputEvent.dataTransfer!==null ||"
          " !(pointerEvent instanceof PointerEvent) ||"
          " !(pointerEvent instanceof MouseEvent) ||"
          " pointerEvent.pointerId!==7 || pointerEvent.width!==3 ||"
          " pointerEvent.height!==4 || pointerEvent.pressure!==0.5 ||"
          " pointerEvent.tiltX!==10 || pointerEvent.tiltY!==-10 ||"
          " pointerEvent.twist!==90 || pointerEvent.pointerType!=='pen' ||"
          " !pointerEvent.isPrimary || pointerEvent.clientX!==8)"
          " throw Error('derived event shape');"
          "var derivedTarget=new EventTarget();"
          "var derivedSeen=false;"
          "derivedTarget.addEventListener('pointerdown',function(e){"
          " derivedSeen=e===pointerEvent && e.currentTarget===derivedTarget;"
          "});"
          "derivedTarget.dispatchEvent(pointerEvent);"
          "var mouseNeedsNew=false;"
          "try{MouseEvent('click');}catch(e){"
          " mouseNeedsNew=e instanceof TypeError;"
          "}"
          "if(!derivedSeen || !mouseNeedsNew)"
          " throw Error('derived event dispatch');",
          "derived-events.js", err, sizeof(err)) == 0,
          err[0] ? err :
          "UI, mouse, keyboard, focus, input, and pointer event interfaces");

    CHECK(jsdom_eval(j,
          "var rangeHost=document.createElement('section');"
          "rangeHost.innerHTML="
          " '<p>alpha <b>beta</b> gamma</p><p>delta</p>';"
          "document.body.appendChild(rangeHost);"
          "var firstRangeParagraph=rangeHost.children[0];"
          "var secondRangeParagraph=rangeHost.children[1];"
          "var range=document.createRange();"
          "if(!(range instanceof Range) || range.startContainer!==document ||"
          " range.endContainer!==document || range.startOffset!==0 ||"
          " range.endOffset!==0 || !range.collapsed)"
          " throw Error('Range defaults');"
          "range.selectNodeContents(firstRangeParagraph);"
          "var rangeClone=range.cloneRange();"
          "var clonedContents=range.cloneContents();"
          "var contextual=range.createContextualFragment("
          " '<i data-range=\"yes\">context</i><u>tail</u>');"
          "if(range.toString()!=='alpha beta gamma' || range.collapsed ||"
          " range.commonAncestorContainer!==firstRangeParagraph ||"
          " !(rangeClone instanceof Range) || rangeClone===range ||"
          " rangeClone.toString()!=='alpha beta gamma' ||"
          " range.compareBoundaryPoints(Range.START_TO_START,rangeClone)!==0 ||"
          " range.compareBoundaryPoints(Range.START_TO_END,rangeClone)!==1 ||"
          " range.compareBoundaryPoints(Range.END_TO_START,rangeClone)!==-1 ||"
          " !range.intersectsNode(firstRangeParagraph.querySelector('b')) ||"
          " range.intersectsNode(secondRangeParagraph) ||"
          " !(clonedContents instanceof DocumentFragment) ||"
          " clonedContents.textContent!=='alpha beta gamma' ||"
          " contextual.children.length!==2 ||"
          " contextual.firstElementChild.localName!=='i' ||"
          " contextual.firstElementChild.dataset.range!=='yes' ||"
          " contextual.textContent!=='contexttail' ||"
          " !range.isPointInRange(firstRangeParagraph,1) ||"
          " range.comparePoint(firstRangeParagraph,0)!==0)"
          " throw Error('Range contents');"
          "range.selectNode(secondRangeParagraph);"
          "if(range.toString()!=='delta' ||"
          " range.cloneContents().firstElementChild.localName!=='p')"
          " throw Error('Range selectNode');"
          "var textRangeNode=document.createTextNode('abcdef');"
          "rangeHost.appendChild(textRangeNode);"
          "var textRange=new Range();"
          "textRange.setStart(textRangeNode,1);"
          "textRange.setEnd(textRangeNode,4);"
          "if(textRange.toString()!=='bcd' ||"
          " textRange.cloneContents().textContent!=='bcd' ||"
          " textRange.comparePoint(textRangeNode,0)!==-1 ||"
          " textRange.comparePoint(textRangeNode,2)!==0 ||"
          " textRange.comparePoint(textRangeNode,5)!==1)"
          " throw Error('Range text boundaries');"
          "var extractedText=textRange.extractContents();"
          "if(extractedText.textContent!=='bcd' ||"
          " textRangeNode.data!=='aef' || !textRange.collapsed ||"
          " textRange.startContainer!==textRangeNode ||"
          " textRange.startOffset!==1)"
          " throw Error('Range text extraction');"
          "var insertionHost=document.createElement('div');"
          "var insertionTail=document.createElement('span');"
          "insertionTail.textContent='tail';"
          "insertionHost.appendChild(insertionTail);"
          "rangeHost.appendChild(insertionHost);"
          "var insertionRange=document.createRange();"
          "insertionRange.selectNodeContents(insertionHost);"
          "insertionRange.collapse(true);"
          "var insertionHead=document.createElement('i');"
          "insertionHead.textContent='head';"
          "insertionRange.insertNode(insertionHead);"
          "if(insertionHost.firstElementChild!==insertionHead ||"
          " insertionHost.textContent!=='headtail')"
          " throw Error('Range insertion');"
          "var surroundHost=document.createElement('div');"
          "surroundHost.innerHTML='<b>x</b><i>y</i>';"
          "rangeHost.appendChild(surroundHost);"
          "var surroundRange=document.createRange();"
          "surroundRange.selectNodeContents(surroundHost);"
          "var surroundMark=document.createElement('mark');"
          "surroundRange.surroundContents(surroundMark);"
          "if(surroundHost.children.length!==1 ||"
          " surroundHost.firstElementChild!==surroundMark ||"
          " surroundMark.children.length!==2 ||"
          " surroundMark.textContent!=='xy' ||"
          " surroundRange.toString()!=='xy')"
          " throw Error('Range surroundContents');"
          "var selection=getSelection();"
          "if(selection!==document.getSelection() ||"
          " !(selection instanceof Selection) || selection.rangeCount!==0 ||"
          " selection.type!=='None' || !selection.isCollapsed ||"
          " selection.anchorNode!==null || selection.toString()!=='')"
          " throw Error('Selection defaults');"
          "selection.addRange(rangeClone);"
          "if(selection.rangeCount!==1 || selection.getRangeAt(0)!==rangeClone ||"
          " selection.anchorNode!==firstRangeParagraph ||"
          " selection.anchorOffset!==0 ||"
          " selection.focusNode!==firstRangeParagraph ||"
          " selection.focusOffset!==firstRangeParagraph.childNodes.length ||"
          " selection.type!=='Range' || selection.isCollapsed ||"
          " selection.direction!=='forward' ||"
          " selection.toString()!=='alpha beta gamma' ||"
          " !selection.containsNode(firstRangeParagraph,true) ||"
          " selection.containsNode(secondRangeParagraph,true))"
          " throw Error('Selection range');"
          "selection.collapseToStart();"
          "if(!selection.isCollapsed || selection.anchorOffset!==0)"
          " throw Error('Selection collapseToStart');"
          "selection.removeRange(rangeClone);"
          "if(selection.rangeCount!==0)"
          " throw Error('Selection removeRange');"
          "rangeClone.selectNodeContents(firstRangeParagraph);"
          "selection.addRange(rangeClone);"
          "selection.collapseToEnd();"
          "if(!selection.isCollapsed ||"
          " selection.anchorOffset!==firstRangeParagraph.childNodes.length)"
          " throw Error('Selection collapseToEnd');"
          "selection.collapse(textRangeNode,1);"
          "if(selection.type!=='Caret' || !selection.isCollapsed ||"
          " selection.anchorNode!==textRangeNode ||"
          " selection.anchorOffset!==1)"
          " throw Error('Selection collapse');"
          "selection.selectAllChildren(secondRangeParagraph);"
          "if(selection.toString()!=='delta')"
          " throw Error('Selection selectAllChildren');"
          "selection.removeAllRanges();"
          "var emptySelectionError=false;"
          "try{selection.getRangeAt(0);}catch(e){"
          " emptySelectionError=e instanceof DOMException &&"
          " e.name==='IndexSizeError';"
          "}"
          "if(selection.rangeCount!==0 || !emptySelectionError)"
          " throw Error('Selection removal');",
          "range-selection.js", err, sizeof(err)) == 0,
          err[0] ? err :
          "bounded Range editing and singleton Selection state");

    CHECK(jsdom_eval(j,
          "var modernRoot=document.createElement('div');"
          "modernRoot.id='dom-modern';modernRoot.className='panel';"
          "modernRoot.classList.add('ready','interactive');"
          "if(modernRoot.classList.length!==3 ||"
          " modernRoot.classList.item(1)!=='ready' ||"
          " !modernRoot.classList.replace('ready','mounted') ||"
          " modernRoot.classList.replace('missing','unused') ||"
          " !modernRoot.classList.toggle('forced',true) ||"
          " modernRoot.classList.toggle('forced',false) ||"
          " modernRoot.classList.contains('forced') ||"
          " modernRoot.classList.value.indexOf('mounted')<0 ||"
          " modernRoot.classList.toString()!==modernRoot.className)"
          " throw Error('DOMTokenList');"
          "var modernStyle=modernRoot.style;"
          "modernStyle.setProperty('border-color','#123456');"
          "modernStyle.setProperty('--accent','teal','important');"
          "modernStyle.setProperty('ignored','value','invalid');"
          "if(modernStyle.length!==2 ||"
          " modernStyle.item(0)!=='border-color' ||"
          " modernStyle.getPropertyValue('border-color')!=='#123456' ||"
          " modernStyle.getPropertyValue('--accent')!=='teal' ||"
          " modernStyle.getPropertyPriority('--accent')!=='important' ||"
          " modernStyle.getPropertyValue('ignored')!=='' ||"
          " modernStyle.removeProperty('border-color')!=='#123456' ||"
          " modernStyle.getPropertyValue('border-color')!=='' ||"
          " modernStyle.removeProperty('missing')!=='')"
          " throw Error('CSSStyleDeclaration methods');"
          "modernStyle.width='20px';"
          "if(modernStyle.width!=='20px' || modernStyle.length!==2 ||"
          " modernStyle.cssText.indexOf('--accent:teal !important;')<0)"
          " throw Error('CSSStyleDeclaration property');"
          "document.body.appendChild(modernRoot);"
          "var modernA=document.createElement('p');"
          "modernA.className='item';modernA.setAttribute('data-kind','x');"
          "modernA.setAttribute('data-user-id','7');"
          "var modernDataset=modernA.dataset;"
          "if(modernDataset!==modernA.dataset ||"
          " modernDataset.kind!=='x' || modernDataset.userId!=='7' ||"
          " Object.keys(modernDataset).join(',').indexOf('userId')<0)"
          " throw Error('dataset read');"
          "modernDataset.userId='8';"
          "if(modernA.getAttribute('data-user-id')!=='8')"
          " throw Error('dataset write');"
          "modernA.setAttribute('data-new-key','fresh');"
          "if(modernA.dataset.newKey!=='fresh')"
          " throw Error('dataset refresh');"
          "var attributeMap=modernA.attributes;"
          "var dataAttribute=attributeMap.getNamedItem('DATA-NEW-KEY');"
          "if(!(attributeMap instanceof NamedNodeMap) ||"
          " attributeMap.length!==modernA.getAttributeNames().length ||"
          " !(attributeMap.item(0) instanceof Attr) ||"
          " !(attributeMap[0] instanceof Attr) ||"
          " attributeMap['data-new-key'].value!=='fresh' ||"
          " attributeMap.item(999)!==null ||"
          " !(dataAttribute instanceof Attr) ||"
          " !(dataAttribute instanceof Node) ||"
          " dataAttribute.name!=='data-new-key' ||"
          " dataAttribute.nodeName!=='data-new-key' ||"
          " dataAttribute.localName!=='data-new-key' ||"
          " dataAttribute.nodeType!==Node.ATTRIBUTE_NODE ||"
          " dataAttribute.ownerElement!==modernA ||"
          " dataAttribute.ownerDocument!==document ||"
          " !dataAttribute.specified || dataAttribute.namespaceURI!==null ||"
          " attributeMap.getNamedItem('missing')!==null ||"
          " attributeMap.getNamedItemNS(null,'data-new-key').value!=='fresh' ||"
          " modernA.getAttributeNode('data-new-key').value!=='fresh')"
          " throw Error('Attr NamedNodeMap');"
          "dataAttribute.value='updated';"
          "if(modernA.getAttribute('data-new-key')!=='updated' ||"
          " dataAttribute.nodeValue!=='updated')"
          " throw Error('Attr live value');"
          "modernA.textContent='A';"
          "modernA.name='shared';"
          "var modernB=document.createElement('p');modernB.textContent='B';"
          "modernB.className='item secondary';modernB.name='shared';"
          "modernRoot.append('lead',modernA,modernB);"
          "var modernHead=document.createElement('span');"
          "modernHead.textContent='head';"
          "modernRoot.prepend(modernHead,'middle');"
          "var identityText=document.createTextNode('identity');"
          "if(modernA.nodeType!==Node.ELEMENT_NODE ||"
          " identityText.nodeType!==Node.TEXT_NODE ||"
          " document.nodeType!==Node.DOCUMENT_NODE ||"
          " modernA.nodeName!=='P' || modernA.localName!=='p' ||"
          " modernA.namespaceURI!=='http://www.w3.org/1999/xhtml' ||"
          " modernA.prefix!==null || modernA.ownerDocument!==document ||"
          " document.ownerDocument!==null || document.nodeName!=='#document' ||"
          " identityText.nodeName!=='#text' ||"
          " identityText.nodeValue!=='identity' ||"
          " !(modernA instanceof Node) || !(modernA instanceof Element) ||"
          " !(modernA instanceof HTMLElement) ||"
          " !(document instanceof Node) || document instanceof Element)"
          " throw Error('Node identity');"
          "identityText.nodeValue='updated';"
          "if(identityText.nodeValue!=='updated' ||"
          " identityText.textContent!=='updated')"
          " throw Error('nodeValue mutation');"
          "if(modernRoot.firstChild.nodeType!==1 ||"
          " modernRoot.firstElementChild!==modernHead ||"
          " modernRoot.lastElementChild!==modernB ||"
          " modernRoot.childElementCount!==3 ||"
          " modernA.previousElementSibling!==modernHead ||"
          " modernA.nextElementSibling!==modernB ||"
          " !modernRoot.isConnected || !modernRoot.contains(modernA) ||"
          " modernRoot.contains(null) ||"
          " !modernRoot.matches('div#dom-modern.panel') ||"
          " !modernA.matches('.item[data-kind=x]') ||"
          " modernA.closest('#dom-modern')!==modernRoot ||"
          " modernRoot.getElementsByClassName('item').length!==2 ||"
          " modernRoot.getElementsByClassName('item secondary')[0]!==modernB ||"
          " document.getElementsByName('shared').length!==2 ||"
          " !document.contains(modernA) ||"
          " !modernA.isSameNode(modernA) || modernA.isSameNode(modernB) ||"
          " !(modernA.compareDocumentPosition(modernB) &"
          "   Node.DOCUMENT_POSITION_FOLLOWING) ||"
          " !(modernRoot.compareDocumentPosition(modernA) &"
          "   Node.DOCUMENT_POSITION_CONTAINED_BY) ||"
          " !(modernA.compareDocumentPosition(modernRoot) &"
          "   Node.DOCUMENT_POSITION_CONTAINS) ||"
          " !modernA.hasAttributes() ||"
          " !modernA.getAttributeNames().includes('data-user-id'))"
          " throw Error('modern traversal');"
          "if(!modernA.toggleAttribute('hidden') ||"
          " !modernA.hasAttribute('hidden') ||"
          " modernA.toggleAttribute('hidden',false) ||"
          " modernA.hasAttribute('hidden'))"
          " throw Error('toggleAttribute');"
          "var modernClone=modernA.cloneNode(true);"
          "if(modernClone===modernA || modernClone.textContent!=='A' ||"
          " modernClone.isConnected || !modernClone.isEqualNode(modernA) ||"
          " modernClone.isSameNode(modernA)) throw Error('cloneNode');"
          "var normalizeNode=document.createElement('div');"
          "normalizeNode.append(new Text('a'),new Text(''),new Text('b'));"
          "normalizeNode.normalize();"
          "if(normalizeNode.childNodes.length!==1 ||"
          " normalizeNode.firstChild.data!=='ab')"
          " throw Error('normalize');"
          "modernRoot.insertBefore(modernClone,modernB);"
          "var modernReplacement=document.createElement('em');"
          "modernReplacement.textContent='replacement';"
          "if(modernRoot.replaceChild(modernReplacement,modernClone)!=="
          "modernClone || modernClone.isConnected)"
          " throw Error('replaceChild');"
          "modernReplacement.remove();modernB.remove();"
          "if(modernReplacement.isConnected || modernB.isConnected)"
          " throw Error('remove');"
          "var finalStrong=document.createElement('strong');"
          "finalStrong.textContent='final';"
          "modernRoot.replaceChildren('done-',finalStrong);"
          "if(modernRoot.textContent!=='done-final' ||"
          " modernRoot.childElementCount!==1 ||"
          " modernRoot.getElementsByTagName('strong')[0]!==finalStrong)"
          " throw Error('replaceChildren');"
          "finalStrong.insertAdjacentHTML('afterbegin',"
          " '<b class=\"adjacent\">bold</b>');"
          "finalStrong.insertAdjacentText('beforeend','-tail');"
          "var adjacentB=finalStrong.querySelector('.adjacent');"
          "adjacentB.outerHTML='<u id=\"outer-replacement\">under</u>';"
          "var adjacentU=document.getElementById('outer-replacement');"
          "var adjacentI=document.createElement('i');"
          "adjacentI.textContent='italic';"
          "finalStrong.insertAdjacentElement('beforebegin',adjacentI);"
          "adjacentI.before('left-');adjacentI.after('-right');"
          "var adjacentEm=document.createElement('em');"
          "adjacentEm.textContent='em';"
          "adjacentI.replaceWith(adjacentEm);"
          "if(!adjacentU || adjacentB.isConnected ||"
          " adjacentEm.previousSibling.textContent!=='left-' ||"
          " adjacentEm.nextSibling.textContent!=='-right' ||"
          " finalStrong.textContent!=='underfinal-tail')"
          " throw Error('adjacent insertion');"
          "var constructedText=new Text('made');"
          "var constructedComment=new Comment();"
          "var characterOps=new Text('abcdef');"
          "constructedText.data='changed';"
          "if(characterOps.substringData(1,3)!=='bcd')"
          " throw Error('substringData');"
          "characterOps.appendData('g');"
          "characterOps.insertData(1,'X');"
          "characterOps.deleteData(2,2);"
          "characterOps.replaceData(2,3,'YZ');"
          "var domError=new DOMException('outside','IndexSizeError');"
          "var caughtDomError=false;"
          "try{characterOps.substringData(99,1);}catch(e){"
          " caughtDomError=e instanceof DOMException &&"
          " e.name==='IndexSizeError' && e.code===DOMException.INDEX_SIZE_ERR;"
          "}"
          "if(!(document instanceof HTMLDocument) ||"
          " !(document instanceof Document) ||"
          " !(constructedText instanceof Text) ||"
          " !(constructedText instanceof CharacterData) ||"
          " !(constructedText instanceof Node) ||"
          " constructedText.data!=='changed' ||"
          " constructedText.nodeValue!=='changed' ||"
          " constructedText.textContent!=='changed' ||"
          " constructedText.length!==7 ||"
          " characterOps.data!=='aXYZg' || characterOps.length!==5 ||"
          " !(domError instanceof DOMException) ||"
          " domError.name!=='IndexSizeError' || domError.message!=='outside' ||"
          " domError.code!==1 ||"
          " domError.toString()!=='IndexSizeError: outside' ||"
          " !caughtDomError ||"
          " !(constructedComment instanceof Comment) ||"
          " !(constructedComment instanceof CharacterData) ||"
          " constructedComment.data!=='' || constructedComment.length!==0)"
          " throw Error('character data identity');"
          "var fragment=document.createDocumentFragment();"
          "var fragmentComment=document.createComment('marker');"
          "var fragmentElement=document.createElement('b');"
          "fragmentElement.textContent='fragment';"
          "fragment.append(fragmentComment,fragmentElement,'-tail');"
          "if(!(fragment instanceof DocumentFragment) ||"
          " !(fragment instanceof Node) ||"
          " fragment.nodeType!==Node.DOCUMENT_FRAGMENT_NODE ||"
          " fragment.nodeName!=='#document-fragment' ||"
          " fragment.ownerDocument!==document || fragment.isConnected ||"
          " fragment.getRootNode()!==fragment ||"
          " !fragment.hasChildNodes() || fragment.childNodes.length!==3 ||"
          " fragment.children.length!==1 ||"
          " fragmentComment.nodeType!==Node.COMMENT_NODE ||"
          " fragmentComment.nodeName!=='#comment' ||"
          " !(fragmentComment instanceof Comment) ||"
          " !(fragmentComment instanceof CharacterData) ||"
          " fragmentComment.nodeValue!=='marker')"
          " throw Error('DocumentFragment identity');"
          "fragmentComment.nodeValue='updated-marker';"
          "var fragmentClone=fragment.cloneNode(true);"
          "if(fragmentClone.childNodes.length!==3 ||"
          " fragmentClone.textContent!=='fragment-tail')"
          " throw Error('DocumentFragment clone');"
          "var fragmentHost=document.createElement('section');"
          "document.body.appendChild(fragmentHost);"
          "fragmentHost.appendChild(fragment);"
          "if(fragment.hasChildNodes() || fragmentHost.childNodes.length!==3 ||"
          " fragmentHost.children.length!==1 ||"
          " fragmentComment.getRootNode()!==document ||"
          " fragmentHost.textContent!=='fragment-tail' ||"
          " document.getRootNode()!==document)"
          " throw Error('DocumentFragment insertion');",
          "modern-dom.js", err, sizeof(err)) == 0,
          err[0] ? err : "modern DOM traversal and mutation suite");

    CHECK(jsdom_eval(j,
          "var svgNS='http://www.w3.org/2000/svg';"
          "var svg=document.createElementNS(svgNS,'svg');"
          "var svgPath=document.createElementNS(svgNS,'path');"
          "svg.appendChild(svgPath);"
          "var custom=document.createElementNS('urn:kestrel:test',"
          " 'k:widget');"
          "var bare=document.createElementNS(null,'plain');"
          "var htmlDiv=document.createElement('div');"
          "var parsedHost=document.createElement('div');"
          "parsedHost.innerHTML='<svg><g><path></path></g></svg>';"
          "var parsedSvg=parsedHost.firstElementChild;"
          "var parsedPath=parsedHost.querySelector('path');"
          "var invalidNamespace=false;"
          "try{document.createElementNS(null,'x:y');}catch(e){"
          " invalidNamespace=e instanceof DOMException &&"
          " e.name==='NamespaceError';"
          "}"
          "if(!(svg instanceof SVGElement) || svg instanceof HTMLElement ||"
          " !(svg instanceof Element) || !(svgPath instanceof SVGElement) ||"
          " svg.namespaceURI!==svgNS || svgPath.namespaceURI!==svgNS ||"
          " svg.tagName!=='svg' || svgPath.localName!=='path' ||"
          " custom.namespaceURI!=='urn:kestrel:test' ||"
          " custom.prefix!=='k' || custom.localName!=='widget' ||"
          " custom instanceof HTMLElement || custom instanceof SVGElement ||"
          " bare.namespaceURI!==null || !(htmlDiv instanceof HTMLElement) ||"
          " !(parsedSvg instanceof SVGElement) ||"
          " !(parsedPath instanceof SVGElement) ||"
          " parsedPath.namespaceURI!==svgNS ||"
          " svg.getElementsByTagNameNS(svgNS,'path')[0]!==svgPath ||"
          " parsedHost.getElementsByTagNameNS('*','path').length!==1 ||"
          " parsedHost.getElementsByTagNameNS(null,'path').length!==0 ||"
          " svg.isEqualNode(document.createElement('svg')) ||"
          " !invalidNamespace)"
          " throw Error('namespace identity');",
          "dom-namespaces.js", err, sizeof(err)) == 0,
          err[0] ? err :
          "HTML, SVG, and custom namespace identity and propagation");

    CHECK(jsdom_eval(j,
          "var traversalRoot=document.createElement('div');"
          "traversalRoot.innerHTML="
          " '<p>A<span>S</span></p><p>B</p><!--C-->';"
          "var iteratorFilter=function(node){"
          " return node.tagName==='SPAN' ? NodeFilter.FILTER_REJECT :"
          " NodeFilter.FILTER_ACCEPT;"
          "};"
          "var iterator=document.createNodeIterator(traversalRoot,"
          " NodeFilter.SHOW_ELEMENT,iteratorFilter);"
          "if(!(iterator instanceof NodeIterator) ||"
          " iterator.root!==traversalRoot ||"
          " iterator.whatToShow!==NodeFilter.SHOW_ELEMENT ||"
          " iterator.filter!==iteratorFilter ||"
          " !iterator.pointerBeforeReferenceNode)"
          " throw Error('NodeIterator shape');"
          "var traversed='',iteratedNode;"
          "while((iteratedNode=iterator.nextNode())!==null)"
          " traversed+=iteratedNode.tagName+';';"
          "if(traversed!=='DIV;P;P;' ||"
          " iterator.referenceNode.textContent!=='B' ||"
          " iterator.previousNode().textContent!=='B' ||"
          " !iterator.pointerBeforeReferenceNode)"
          " throw Error('NodeIterator traversal');"
          "iterator.detach();"
          "var walkerFilter={acceptNode:function(node){"
          " return node.textContent==='AS' ? NodeFilter.FILTER_REJECT :"
          " NodeFilter.FILTER_ACCEPT;"
          "}};"
          "var walker=document.createTreeWalker(traversalRoot,"
          " NodeFilter.SHOW_ELEMENT,walkerFilter);"
          "if(!(walker instanceof TreeWalker) ||"
          " walker.currentNode!==traversalRoot ||"
          " walker.filter!==walkerFilter ||"
          " walker.nextNode().textContent!=='B' ||"
          " walker.parentNode()!==traversalRoot ||"
          " walker.firstChild().textContent!=='B')"
          " throw Error('TreeWalker traversal');"
          "var outsideWalker=false;"
          "try{walker.currentNode=document.body;}catch(e){"
          " outsideWalker=e instanceof DOMException &&"
          " e.name==='NotFoundError';"
          "}"
          "if(!outsideWalker) throw Error('TreeWalker root guard');",
          "dom-traversal.js", err, sizeof(err)) == 0,
          err[0] ? err :
          "NodeIterator, TreeWalker, and NodeFilter traversal");

    CHECK(jsdom_eval(j,
          "var mutationTarget=document.createElement('div');"
          "var mutationText=document.createTextNode('before');"
          "mutationTarget.appendChild(mutationText);"
          "document.body.appendChild(mutationTarget);"
          "var mutationCalls=0,mutationContext=false;"
          "var mutationObserver=new MutationObserver(function(records,same){"
          " mutationCalls++;"
          " mutationContext=this===mutationObserver && same===mutationObserver;"
          " if(records.length!==6) throw Error('mutation record count');"
          " if(!(records[0] instanceof MutationRecord) ||"
          "    records[0].type!=='attributes' ||"
          "    records[0].target!==mutationTarget ||"
          "    records[0].attributeName!=='data-watch' ||"
          "    records[0].oldValue!==null ||"
          "    records[0].addedNodes.length!==0 ||"
          "    records[0].removedNodes.length!==0)"
          "   throw Error('first attribute record');"
          " if(records[1].oldValue!=='first' ||"
          "    records[2].attributeName!=='class' ||"
          "    records[3].attributeName!=='style')"
          "   throw Error('attribute old values');"
          " if(records[4].type!=='childList' ||"
          "    records[4].addedNodes[0].textContent!=='child' ||"
          "    records[4].removedNodes.length!==0 ||"
          "    records[4].target!==mutationTarget)"
          "   throw Error('child record');"
          " if(records[5].type!=='characterData' ||"
          "    records[5].target!==mutationText ||"
          "    records[5].oldValue!=='before' ||"
          "    mutationText.nodeValue!=='after')"
          "   throw Error('character record');"
          " document.body.setAttribute('data-mutation-observer','delivered');"
          "});"
          "if(!(mutationObserver instanceof MutationObserver))"
          " throw Error('observer identity');"
          "mutationObserver.observe(mutationTarget,{attributes:true,"
          " attributeOldValue:true,childList:true,subtree:true,"
          " characterData:true,characterDataOldValue:true});"
          "mutationTarget.setAttribute('data-watch','first');"
          "mutationTarget.setAttribute('data-watch','second');"
          "mutationTarget.classList.add('watching');"
          "mutationTarget.style.color='red';"
          "var mutationChild=document.createElement('span');"
          "mutationChild.textContent='child';"
          "mutationTarget.appendChild(mutationChild);"
          "mutationText.nodeValue='after';"
          "if(mutationCalls!==0) throw Error('observer ran synchronously');"
          "var drainedCalls=0;"
          "var drainedTarget=document.createElement('div');"
          "var drainedSecond=document.createElement('div');"
          "var drainedObserver=new MutationObserver(function(){"
          " drainedCalls++;"
          "});"
          "drainedObserver.observe(drainedTarget,{attributeOldValue:true,"
          " attributeFilter:['DATA-PENDING']});"
          "drainedObserver.observe(drainedSecond,{attributes:true});"
          "drainedTarget.setAttribute('data-ignored','no');"
          "drainedTarget.setAttribute('data-pending','yes');"
          "drainedSecond.setAttribute('data-second','yes');"
          "var drainedRecords=drainedObserver.takeRecords();"
          "if(drainedRecords.length!==2 ||"
          " drainedRecords[0].attributeName!=='data-pending' ||"
          " drainedRecords[1].attributeName!=='data-second' ||"
          " drainedObserver.takeRecords().length!==0)"
          " throw Error('takeRecords drain');"
          "drainedTarget.setAttribute('data-pending','again');"
          "drainedObserver.disconnect();"
          "var observerNeedsNew=false,observerNeedsType=false;"
          "try{MutationObserver(function(){});}catch(e){"
          " observerNeedsNew=e instanceof TypeError;"
          "}"
          "try{new MutationObserver(function(){}).observe(drainedTarget,{});}"
          "catch(e){observerNeedsType=e instanceof TypeError;}"
          "if(!observerNeedsNew || !observerNeedsType)"
          " throw Error('observer validation');",
          "mutation-observer.js", err, sizeof(err)) == 0,
          err[0] ? err : "queue bounded MutationObserver records");
    CHECK(!dom_get_attr(doc->body, "data-mutation-observer"),
          "MutationObserver callback waits for a checkpoint");
    CHECK(jsdom_pump(j, err, sizeof(err)) >= 1,
          err[0] ? err : "MutationObserver checkpoint delivery");
    CHECK(jsdom_eval(j,
          "if(mutationCalls!==1 || !mutationContext || drainedCalls!==0 ||"
          " mutationObserver.takeRecords().length!==0)"
          " throw Error('observer delivery state');"
          "mutationObserver.disconnect();",
          "mutation-observer-after.js", err, sizeof(err)) == 0 &&
          dom_get_attr(doc->body, "data-mutation-observer") &&
          !strcmp(dom_get_attr(doc->body, "data-mutation-observer"),
                  "delivered"),
          err[0] ? err :
          "MutationObserver records, context, drain, and disconnect");

    CHECK(jsdom_eval(j,
          "document.addEventListener('DOMContentLoaded', function(){"
          " document.body.setAttribute('data-ready','yes'); });"
          "setTimeout(function(){"
          " document.getElementById('go').innerHTML='<b>Timer</b>';"
          "}, 1);",
          "events.js", err, sizeof(err)) == 0, "register document event/timer");
    CHECK(jsdom_eval(j,
          "if (atob(btoa('Kestrel')) !== 'Kestrel') throw Error('base64');"
          "if (navigator.platform.indexOf('KestrelOS') < 0 ||"
          " navigator.oscpu.indexOf('KestrelOS') < 0 ||"
          " navigator.appCodeName!=='Mozilla' ||"
          " navigator.appName!=='Netscape' ||"
          " navigator.product!=='Gecko' || navigator.vendor!=='' ||"
          " navigator.language!=='en-US' ||"
          " navigator.languages.join(',')!=='en-US,en' ||"
          " navigator.hardwareConcurrency!==4 || !navigator.onLine ||"
          " !navigator.cookieEnabled || navigator.maxTouchPoints!==0 ||"
          " navigator.webdriver || navigator.pdfViewerEnabled ||"
          " navigator.doNotTrack!==null ||"
          " typeof navigator.sendBeacon!=='function' ||"
          " innerWidth!==800 || innerHeight!==600 ||"
          " outerWidth!==800 || outerHeight!==600 ||"
          " devicePixelRatio!==1 || screen.width!==800 ||"
          " screen.height!==600 || screen.availWidth!==800 ||"
          " screen.availHeight!==600 || screen.colorDepth!==24 ||"
          " screen.pixelDepth!==24 ||"
          " screen.orientation.type!=='landscape-primary')"
          " throw Error('navigator');",
          "web-globals.js", err, sizeof(err)) == 0,
          "browser utility globals");
    CHECK(jsdom_eval(j,
          "var wide=matchMedia('screen and (min-width: 700px) and "
          "(orientation: landscape)');"
          "var narrow=matchMedia('(max-width: 799px)');"
          "var printQuery=matchMedia('print');"
          "if(!(wide instanceof EventTarget) || !wide.matches ||"
          " wide.media.indexOf('min-width')<0 || wide.onchange!==null ||"
          " narrow.matches || printQuery.matches)"
          " throw Error('media query result');"
          "var mediaChanges=0;"
          "function onMediaChange(){mediaChanges++;}"
          "wide.addListener(onMediaChange);"
          "wide.dispatchEvent(new Event('change'));"
          "wide.removeListener(onMediaChange);"
          "wide.dispatchEvent(new Event('change'));"
          "if(mediaChanges!==1) throw Error('media listener aliases');",
          "media-query.js", err, sizeof(err)) == 0,
          err[0] ? err : "matchMedia shares CSS media evaluation");
    CHECK(jsdom_dispatch_document(j, "DOMContentLoaded",
                                  err, sizeof(err)) == 1,
          "dispatch DOMContentLoaded");
    CHECK(!strcmp(dom_get_attr(doc->body, "data-ready"), "yes"),
          "document event listener ran");
    CHECK(jsdom_pump(j, err, sizeof(err)) == 1, "timer pump ran callback");
    CHECK(button->first_child && button->first_child->type == DOM_ELEMENT &&
          button->first_child->tag_id == HTAG_B,
          "innerHTML parsed a fragment");
    text = dom_text_content(button, &text_len);
    CHECK(text && !strcmp(text, "Timer"), "innerHTML content visible");
    free(text);

    CHECK(jsdom_eval(j,
          "var intervalRuns=0;"
          "var intervalId=setInterval(function(){"
          " intervalRuns++;"
          " document.body.setAttribute('data-interval',''+intervalRuns);"
          " if(intervalRuns===2) clearInterval(intervalId);"
          "},1);"
          "queueMicrotask(function(){"
          " document.body.setAttribute('data-microtask','queued');"
          "});",
          "event-loop.js", err, sizeof(err)) == 0,
          err[0] ? err : "queue event-loop tasks");
    CHECK(!dom_get_attr(doc->body, "data-microtask"),
          "microtask waits for checkpoint");
    CHECK(jsdom_pump(j, err, sizeof(err)) >= 2,
          err[0] ? err : "first event-loop turn");
    CHECK(!strcmp(dom_get_attr(doc->body, "data-microtask"), "queued") &&
          !strcmp(dom_get_attr(doc->body, "data-interval"), "1"),
          "microtask and interval dispatch at checkpoint");
    CHECK(jsdom_pump(j, err, sizeof(err)) >= 1 &&
          !strcmp(dom_get_attr(doc->body, "data-interval"), "2"),
          "repeating timer advances through explicit states");
    CHECK(jsdom_pump(j, err, sizeof(err)) == 0,
          "clearInterval cancels future task turns");

    CHECK(jsdom_eval(j,
          "var timerArguments='',animationTimestamp=-1,idleRemaining=-1;"
          "var cancelledAnimation=0,cancelledIdle=0;"
          "setTimeout(function(a,b){timerArguments=a+b;},1,'left','right');"
          "var cancelledAnimationId=requestAnimationFrame(function(){"
          " cancelledAnimation++;});"
          "cancelAnimationFrame(cancelledAnimationId);"
          "requestAnimationFrame(function(timestamp){"
          " animationTimestamp=timestamp;});"
          "var cancelledIdleId=requestIdleCallback(function(){"
          " cancelledIdle++;});"
          "cancelIdleCallback(cancelledIdleId);"
          "requestIdleCallback(function(deadline){"
          " if(deadline.didTimeout) throw Error('idle timeout');"
          " idleRemaining=deadline.timeRemaining();});"
          "if(typeof performance.timeOrigin!=='number')"
          " throw Error('performance timeOrigin');",
          "timing-compat.js", err, sizeof(err)) == 0,
          err[0] ? err : "queue timer arguments, animation, and idle work");
    CHECK(jsdom_eval(j,
          "if(timerArguments!=='' || animationTimestamp!==-1 ||"
          " idleRemaining!==-1) throw Error('timing ran synchronously');",
          "timing-before-pump.js", err, sizeof(err)) == 0,
          err[0] ? err : "timing callbacks wait for checkpoint");
    CHECK(jsdom_pump(j, err, sizeof(err)) >= 3,
          err[0] ? err : "timing compatibility callbacks ran");
    CHECK(jsdom_eval(j,
          "if(timerArguments!=='leftright' || animationTimestamp<0 ||"
          " idleRemaining<=0 || cancelledAnimation!==0 || cancelledIdle!==0)"
          " throw Error('timing callback state');",
          "timing-after-pump.js", err, sizeof(err)) == 0,
          err[0] ? err : "timing arguments, timestamps, deadlines, and cancellation");

    CHECK(jsdom_eval(j,
          "var bytes=new Uint8Array([1,258,-1,4]);"
          "if(bytes.length!==4 || bytes.byteLength!==4 ||"
          " bytes[0]!==1 || bytes[1]!==2 || bytes[2]!==255)"
          " throw Error('construct');"
          "if(!ArrayBuffer.isView(bytes) ||"
          " ArrayBuffer.isView(bytes.buffer)) throw Error('isView');"
          "var shared=bytes.subarray(1,3);"
          "if(shared.byteOffset!==1 || shared.buffer!==bytes.buffer)"
          " throw Error('subarray');"
          "shared[0]=9;"
          "if(bytes[1]!==9) throw Error('shared write');"
          "bytes.set(bytes.subarray(0,3),1);"
          "if(bytes[0]!==1 || bytes[1]!==1 || bytes[2]!==9 ||"
          " bytes[3]!==255) throw Error('overlap set');"
          "var copied=bytes.slice(1,3);copied.fill(7);"
          "if(copied[0]!==7 || copied[1]!==7 || bytes[1]!==1)"
          " throw Error('slice/fill');"
          "if(!WebAssembly.validate(new Uint8Array([0,97,115,109,1,0,0,0])))"
          " throw Error('wasm typed bytes');",
          "uint8array.js", err, sizeof(err)) == 0,
          err[0] ? err : "Uint8Array views and byte operations");

    CHECK(jsdom_eval(j,
          "var codec=new TextEncoder();"
          "var encoded=codec.encode('Kestrel-é');"
          "if(encoded.length!==10 ||"
          " new TextDecoder().decode(encoded)!=='Kestrel-é')"
          " throw Error('text codec');"
          "var params=new URLSearchParams({q:'hello world',page:2});"
          "params.append('tag','os');params.append('tag','browser');"
          "if(params.getAll('tag').join(',')!=='os,browser' ||"
          " params.toString()!=='q=hello+world&page=2&tag=os&tag=browser')"
          " throw Error('url params');",
          "modern-webapi.js", err, sizeof(err)) == 0,
          err[0] ? err : "text codecs and URLSearchParams");

    CHECK(jsdom_eval(j,
          "var parsed=new URL('../api?q=hello%20world#part',"
          " 'https://user:pw@example.test:8443/a/b');"
          "if(parsed.origin!=='https://example.test:8443' ||"
          " parsed.protocol!=='https:' || parsed.username!=='user' ||"
          " parsed.password!=='pw' ||"
          " parsed.host!=='example.test:8443' ||"
          " parsed.hostname!=='example.test' || parsed.port!=='8443' ||"
          " parsed.pathname!=='/api' || parsed.search!=='?q=hello%20world' ||"
          " parsed.hash!=='#part' ||"
          " parsed.searchParams.get('q')!=='hello world')"
          " throw Error('parse properties');"
          "var live=parsed.searchParams;"
          "live.append('tag','a b');"
          "if(parsed.href!=="
          " 'https://user:pw@example.test:8443/api?"
          "q=hello+world&tag=a+b#part') throw Error('live append');"
          "parsed.search='?x=1&x=2';"
          "if(live!==parsed.searchParams || live.getAll('x').join(',')!=='1,2')"
          " throw Error('live replace');"
          "live.set('x','3');parsed.pathname='/v 1';parsed.hash='done';"
          "parsed.hostname='other.test';parsed.port='443';"
          "if(parsed.href!=="
          " 'https://user:pw@other.test/v%201?x=3#done')"
          " throw Error('mutations '+parsed.href);"
          "if(!URL.canParse('/ok','https://example.test/base') ||"
          " URL.canParse('relative-only')) throw Error('canParse');"
          "var noNew=false;try{URL('https://example.test/');}"
          "catch(e){noNew=e instanceof TypeError;}"
          "if(!noNew) throw Error('construct');",
          "url-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "URL parsing, mutation, and live searchParams");

    CHECK(jsdom_eval(j,
          "var headers=new Headers({'X-Test':' one ','X-Count':2});"
          "if(headers.get('x-test')!=='one' ||"
          " headers.get('X-COUNT')!=='2' || !headers.has('x-test'))"
          " throw Error('record initializer');"
          "headers.append('X-Test','two');"
          "if(headers.get('x-test')!=='one, two') throw Error('append');"
          "headers.set('X-Test',' replacement ');"
          "headers.delete('x-count');"
          "if(headers.get('x-test')!=='replacement' ||"
          " headers.has('x-count')) throw Error('set delete');"
          "var pairs=new Headers([['A','1'],['a','2'],['B','3']]);"
          "if(pairs.get('a')!=='1, 2') throw Error('pair initializer');"
          "var clone=new Headers(pairs);pairs.set('a','changed');"
          "if(clone.get('a')!=='1, 2') throw Error('clone isolation');"
          "var visited='';"
          "clone.forEach((value,name,parent)=>{"
          " if(parent!==clone) throw Error('forEach parent');"
          " visited+=name+'='+value+';';"
          "});"
          "if(visited!=='a=1, 2;b=3;') throw Error('forEach order');"
          "var headerEntries=clone.entries();"
          "var headerEntryOne=headerEntries.next();"
          "var headerEntryTwo=headerEntries.next();"
          "var headerEntryDone=headerEntries.next();"
          "if(headerEntryOne.done || headerEntryOne.value.join('=')!=="
          " 'a=1, 2' || headerEntryTwo.value.join('=')!=='b=3' ||"
          " !headerEntryDone.done || headerEntryDone.value!==undefined)"
          " throw Error('Headers entries');"
          "if(clone.keys().next().value!=='a' ||"
          " clone.values().next().value!=='1, 2')"
          " throw Error('Headers keys values');"
          "var invalidHeader=false;"
          "try{headers.set('bad name','x');}"
          "catch(e){invalidHeader=e instanceof TypeError;}"
          "var headersNeedNew=false;"
          "try{Headers();}catch(e){headersNeedNew=e instanceof TypeError;}"
          "var forbiddenFetchHeader=false;"
          "try{fetch('/blocked',{headers:{Cookie:'secret'}});}"
          "catch(e){forbiddenFetchHeader=e instanceof TypeError;}"
          "if(!invalidHeader || !headersNeedNew || !forbiddenFetchHeader)"
          " throw Error('Headers validation');",
          "headers.js", err, sizeof(err)) == 0,
          err[0] ? err : "constructible bounded Headers collection");

    CHECK(jsdom_eval(j,
          "var randomA=new Uint8Array(32);"
          "var randomB=new Uint8Array(32);"
          "if(crypto.getRandomValues(randomA)!==randomA)"
          " throw Error('random identity');"
          "crypto.getRandomValues(randomB);"
          "var differs=false,nonzero=false;"
          "for(var ri=0;ri<randomA.length;ri++){"
          " if(randomA[ri]!==randomB[ri]) differs=true;"
          " if(randomA[ri]!==0) nonzero=true;"
          "}"
          "var uuid=crypto.randomUUID();"
          "if(!differs || !nonzero || uuid.length!==36 ||"
          " uuid[8]!=='-' || uuid[13]!=='-' || uuid[18]!=='-' ||"
          " uuid[23]!=='-' || uuid[14]!=='4' ||"
          " '89ab'.indexOf(uuid[19])<0) throw Error('secure random shape');"
          "var randomTypeFailed=false;"
          "try{crypto.getRandomValues([]);}"
          "catch(e){randomTypeFailed=e instanceof TypeError;}"
          "var randomQuotaFailed=false;"
          "try{crypto.getRandomValues(new Uint8Array(65537));}"
          "catch(e){randomQuotaFailed=e instanceof RangeError;}"
          "if(!randomTypeFailed || !randomQuotaFailed)"
          " throw Error('secure random validation');"
          "crypto.subtle.digest({name:'sha-256'},"
          " new TextEncoder().encode('abc')).then(buffer=>{"
          " var bytes=new Uint8Array(buffer),hex='';"
          " for(var di=0;di<bytes.length;di++){"
          "  var part=bytes[di].toString(16);"
          "  hex+=(part.length===1?'0':'')+part;"
          " }"
          " document.body.setAttribute('data-digest',hex);"
          "});"
          "Promise.all(["
          " crypto.subtle.digest('SHA-1',"
          "  new TextEncoder().encode('abc')),"
          " crypto.subtle.digest('SHA-384',"
          "  new TextEncoder().encode('abc')),"
          " crypto.subtle.digest('SHA-512',"
          "  new TextEncoder().encode('abc'))"
          "]).then(buffers=>{"
          " var joined='';"
          " for(var bi=0;bi<buffers.length;bi++){"
          "  var wideBytes=new Uint8Array(buffers[bi]);"
          "  for(var wi=0;wi<wideBytes.length;wi++){"
          "   var widePart=wideBytes[wi].toString(16);"
          "   joined+=(widePart.length===1?'0':'')+widePart;"
          "  }"
          "  joined+='|';"
          " }"
          " document.body.setAttribute('data-wide-digests',joined);"
          "});"
          "crypto.subtle.digest('MD5',new Uint8Array([1]))"
          ".catch(reason=>{"
          " document.body.setAttribute('data-digest-reject',reason.name);"
          "});",
          "crypto-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "kernel-backed Web Crypto randomness");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "Web Crypto digest Promise checkpoint");
    CHECK(dom_get_attr(doc->body, "data-digest") &&
          !strcmp(dom_get_attr(doc->body, "data-digest"),
                  "ba7816bf8f01cfea414140de5dae2223"
                  "b00361a396177a9cb410ff61f20015ad") &&
          dom_get_attr(doc->body, "data-digest-reject") &&
          !strcmp(dom_get_attr(doc->body, "data-digest-reject"),
                  "NotSupportedError") &&
          dom_get_attr(doc->body, "data-wide-digests") &&
          !strcmp(dom_get_attr(doc->body, "data-wide-digests"),
                  "a9993e364706816aba3e25717850c26c9cd0d89d|"
                  "cb00753f45a35e8bb5a03d699ac65007"
                  "272c32ab0eded1631a8b605a43ff5bed"
                  "8086072ba1e7cc2358baeca134c825a7|"
                  "ddaf35a193617abacc417349ae204131"
                  "12e6fa4e89a97ea20a9eeee64b55d39"
                  "a2192992a274fc1a836ba3c23a3feeb"
                  "bd454d4423643ce80e2a9ac94fa54ca49f|"),
          "Web Crypto SHA-2 digests and rejection");

    CHECK(jsdom_eval(j,
          "var nestedBlob=new Blob(['!']);"
          "var madeBlob=new Blob(['A',new Uint8Array([66,67]),nestedBlob],"
          " {type:'Text/Plain'});"
          "if(!(madeBlob instanceof Blob) || madeBlob.size!==4 ||"
          " madeBlob.type!=='text/plain') throw Error('Blob shape');"
          "var blobSlice=madeBlob.slice(1,-1,'Text/Custom');"
          "if(blobSlice.size!==2 || blobSlice.type!=='text/custom')"
          " throw Error('Blob slice shape');"
          "madeBlob.text().then(text=>{"
          " document.body.setAttribute('data-blob-text',text);"
          "});"
          "blobSlice.arrayBuffer().then(buffer=>{"
          " document.body.setAttribute('data-blob-slice',"
          " new TextDecoder().decode(buffer));"
          "});"
          "madeBlob.bytes().then(bytes=>{"
          " document.body.setAttribute('data-blob-bytes',"
          " bytes.length+'-'+bytes[0]+'-'+bytes[3]);"
          "});"
          "var blobResponse=new Response(madeBlob);"
          "if(blobResponse.headers.get('content-type')!=='text/plain')"
          " throw Error('Blob Response type');"
          "blobResponse.text().then(text=>{"
          " document.body.setAttribute('data-blob-response',text);"
          "});"
          "var blobRequest=new Request('/blob',{method:'POST',body:madeBlob});"
          "if(blobRequest.headers.get('content-type')!=='text/plain')"
          " throw Error('Blob Request type');"
          "var madeFile=new File(['DATA'],'report.txt',"
          " {type:'Text/CSV',lastModified:1234});"
          "if(!(madeFile instanceof File) || !(madeFile instanceof Blob) ||"
          " madeFile.name!=='report.txt' || madeFile.size!==4 ||"
          " madeFile.type!=='text/csv' || madeFile.lastModified!==1234 ||"
          " madeFile.webkitRelativePath!=='') throw Error('File shape');"
          "var fileSlice=madeFile.slice(1,3);"
          "if(!(fileSlice instanceof Blob) || fileSlice instanceof File ||"
          " fileSlice.size!==2) throw Error('File slice');"
          "madeFile.text().then(text=>{"
          " document.body.setAttribute('data-file-text',text);"
          "});"
          "var textReader=new FileReader();"
          "var readerEvents='';"
          "textReader.onloadstart=()=>{readerEvents+='start;';};"
          "textReader.onprogress=event=>{"
          " if(!event.lengthComputable || event.loaded!==4 || event.total!==4)"
          "  throw Error('FileReader progress');"
          " readerEvents+='progress;';"
          "};"
          "textReader.onload=()=>{"
          " readerEvents+='load;';"
          " document.body.setAttribute('data-reader-text',textReader.result);"
          "};"
          "textReader.onloadend=()=>{"
          " readerEvents+='end;';"
          " document.body.setAttribute('data-reader-events',readerEvents);"
          "};"
          "textReader.readAsText(madeFile);"
          "if(!(textReader instanceof FileReader) ||"
          " !(textReader instanceof EventTarget) ||"
          " textReader.readyState!==FileReader.LOADING ||"
          " textReader.result!==null || textReader.error!==null ||"
          " textReader.EMPTY!==0 || textReader.DONE!==2)"
          " throw Error('FileReader loading state');"
          "var bufferReader=new FileReader();"
          "bufferReader.onload=()=>{"
          " document.body.setAttribute('data-reader-buffer',"
          " new TextDecoder().decode(bufferReader.result));"
          "};"
          "bufferReader.readAsArrayBuffer(madeFile);"
          "var binaryReader=new FileReader();"
          "binaryReader.onload=()=>{"
          " document.body.setAttribute('data-reader-binary',"
          " binaryReader.result);"
          "};"
          "binaryReader.readAsBinaryString(madeFile);"
          "var dataReader=new FileReader();"
          "dataReader.onload=()=>{"
          " document.body.setAttribute('data-reader-url',dataReader.result);"
          "};"
          "dataReader.readAsDataURL(madeFile);"
          "var abortReader=new FileReader();"
          "var abortEvents='';"
          "abortReader.onabort=()=>{abortEvents+='abort;';};"
          "abortReader.onloadend=()=>{"
          " abortEvents+='end;';"
          " document.body.setAttribute('data-reader-abort',"
          " abortReader.error.name+'-'+abortEvents);"
          "};"
          "abortReader.readAsText(madeFile);abortReader.abort();"
          "if(abortReader.readyState!==FileReader.DONE ||"
          " abortReader.result!==null || abortReader.error.name!=='AbortError')"
          " throw Error('FileReader abort state');"
          "var blobNeedsNew=false;"
          "try{Blob();}catch(e){blobNeedsNew=e instanceof TypeError;}"
          "var fileNeedsNew=false;"
          "try{File([], 'x');}catch(e){fileNeedsNew=e instanceof TypeError;}"
          "var readerNeedsNew=false;"
          "try{FileReader();}catch(e){readerNeedsNew=e instanceof TypeError;}"
          "if(!blobNeedsNew || !fileNeedsNew || !readerNeedsNew)"
          " throw Error('Blob/File constructor');",
          "blob-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "bounded Blob construction, slicing, and readers");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "Blob reader Promise checkpoint");
    CHECK(dom_get_attr(doc->body, "data-blob-text") &&
          !strcmp(dom_get_attr(doc->body, "data-blob-text"), "ABC!") &&
          dom_get_attr(doc->body, "data-blob-slice") &&
          !strcmp(dom_get_attr(doc->body, "data-blob-slice"), "BC") &&
          dom_get_attr(doc->body, "data-blob-bytes") &&
          !strcmp(dom_get_attr(doc->body, "data-blob-bytes"), "4-65-33") &&
          dom_get_attr(doc->body, "data-blob-response") &&
          !strcmp(dom_get_attr(doc->body, "data-blob-response"), "ABC!") &&
          dom_get_attr(doc->body, "data-file-text") &&
          !strcmp(dom_get_attr(doc->body, "data-file-text"), "DATA") &&
          dom_get_attr(doc->body, "data-reader-text") &&
          !strcmp(dom_get_attr(doc->body, "data-reader-text"), "DATA") &&
          dom_get_attr(doc->body, "data-reader-events") &&
          !strcmp(dom_get_attr(doc->body, "data-reader-events"),
                  "start;progress;load;end;") &&
          dom_get_attr(doc->body, "data-reader-buffer") &&
          !strcmp(dom_get_attr(doc->body, "data-reader-buffer"), "DATA") &&
          dom_get_attr(doc->body, "data-reader-binary") &&
          !strcmp(dom_get_attr(doc->body, "data-reader-binary"), "DATA") &&
          dom_get_attr(doc->body, "data-reader-url") &&
          !strcmp(dom_get_attr(doc->body, "data-reader-url"),
                  "data:text/csv;base64,REFUQQ==") &&
          dom_get_attr(doc->body, "data-reader-abort") &&
          !strcmp(dom_get_attr(doc->body, "data-reader-abort"),
                  "AbortError-abort;end;"),
          "Blob, File, and asynchronous FileReader paths");

    CHECK(jsdom_eval(j,
          "var objectUrl=URL.createObjectURL("
          " new Blob(['OBJECT-DATA'],{type:'Text/Custom'}));"
          "if(objectUrl.indexOf('blob:https://example.test/')!==0)"
          " throw Error('object URL shape');"
          "fetch(objectUrl).then(response=>{"
          " if(response.status!==200 || response.url!==objectUrl ||"
          "    response.headers.get('content-type')!=='text/custom')"
          "  throw Error('object URL response');"
          " return response.blob();"
          "}).then(blob=>blob.text().then(text=>{"
          " document.body.setAttribute('data-object-url',"
          " blob.type+'-'+text);"
          " URL.revokeObjectURL(objectUrl);"
          " return fetch(objectUrl);"
          "})).then(()=>{"
          " document.body.setAttribute('data-object-revoked','bad');"
          "},()=>{"
          " document.body.setAttribute('data-object-revoked','ok');"
          "});",
          "object-url.js", err, sizeof(err)) == 0,
          err[0] ? err : "bounded Blob object URL creation");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "Blob object URL fetch/revoke checkpoints");
    CHECK(dom_get_attr(doc->body, "data-object-url") &&
          !strcmp(dom_get_attr(doc->body, "data-object-url"),
                  "text/custom-OBJECT-DATA") &&
          dom_get_attr(doc->body, "data-object-revoked") &&
          !strcmp(dom_get_attr(doc->body, "data-object-revoked"), "ok"),
          "Blob object URLs preserve bytes, MIME type, and revocation");

    CHECK(jsdom_eval(j,
          "var multipart=new FormData();"
          "multipart.append('tag','one');multipart.append('tag','two');"
          "var uploadBlob=new Blob(['FILE'],{type:'text/plain'});"
          "multipart.append('upload',uploadBlob,'note.txt');"
          "var uploadFile=new File(['CSV'],'table.csv',{type:'text/csv'});"
          "multipart.append('nativeFile',uploadFile);"
          "if(!(multipart instanceof FormData) ||"
          " multipart.get('tag')!=='one' ||"
          " multipart.getAll('tag').join(',')!=='one,two' ||"
          " multipart.get('upload')!==uploadBlob ||"
          " !multipart.has('upload')) throw Error('FormData values');"
          "multipart.set('tag','replacement');"
          "multipart.delete('missing');"
          "if(multipart.getAll('tag').join(',')!=='replacement')"
          " throw Error('FormData set');"
          "var formOrder='';"
          "multipart.forEach((value,name,parent)=>{"
          " if(parent!==multipart) throw Error('FormData parent');"
          " formOrder+=name+';';"
          "});"
          "if(formOrder!=='upload;nativeFile;tag;')"
          " throw Error('FormData order');"
          "var formEntries=multipart.entries();"
          "var formEntryOne=formEntries.next();"
          "var formEntryTwo=formEntries.next();"
          "if(formEntryOne.value[0]!=='upload' ||"
          " formEntryOne.value[1]!==uploadBlob ||"
          " formEntryTwo.value[0]!=='nativeFile' ||"
          " formEntryTwo.value[1]!==uploadFile ||"
          " multipart.keys().next().value!=='upload' ||"
          " multipart.values().next().value!==uploadBlob)"
          " throw Error('FormData iterators');"
          "var multipartRequest=new Request('/multipart',{"
          " method:'POST',body:multipart});"
          "var multipartType=multipartRequest.headers.get('content-type');"
          "if(multipartType.indexOf('multipart/form-data; boundary=')!==0)"
          " throw Error('FormData type');"
          "multipartRequest.text().then(body=>{"
          " var ok=body.indexOf('name=\"tag\"')>=0 &&"
          " body.indexOf('replacement')>=0 &&"
          " body.indexOf('name=\"upload\"; filename=\"note.txt\"')>=0 &&"
          " body.indexOf('Content-Type: text/plain')>=0 &&"
          " body.indexOf('FILE')>=0 &&"
          " body.indexOf('name=\"nativeFile\"; filename=\"table.csv\"')>=0 &&"
          " body.indexOf('Content-Type: text/csv')>=0 &&"
          " body.indexOf('CSV')>=0;"
          " document.body.setAttribute('data-formdata',ok?'ok':'bad');"
          "});"
          "new Request('/multipart-reader',{method:'POST',body:multipart})"
          ".formData().then(decoded=>{"
          " var decodedUpload=decoded.get('upload');"
          " var decodedNative=decoded.get('nativeFile');"
          " Promise.all([decodedUpload.text(),decodedNative.text()])"
          " .then(texts=>{"
          "  var ok=decoded.get('tag')==='replacement' &&"
          "  decodedUpload instanceof File &&"
          "  decodedUpload.name==='note.txt' &&"
          "  decodedUpload.type==='text/plain' && texts[0]==='FILE' &&"
          "  decodedNative instanceof File &&"
          "  decodedNative.name==='table.csv' &&"
          "  decodedNative.type==='text/csv' && texts[1]==='CSV';"
          "  document.body.setAttribute('data-formdata-read',"
          "  ok?'ok':'bad');"
          " });"
          "});"
          "var formNeedsNew=false;"
          "try{FormData();}catch(e){formNeedsNew=e instanceof TypeError;}"
          "if(!formNeedsNew) throw Error('FormData constructor');",
          "formdata-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "FormData collection and multipart encoding");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "FormData body Promise checkpoint");
    CHECK(dom_get_attr(doc->body, "data-formdata") &&
          !strcmp(dom_get_attr(doc->body, "data-formdata"), "ok") &&
          dom_get_attr(doc->body, "data-formdata-read") &&
          !strcmp(dom_get_attr(doc->body, "data-formdata-read"), "ok"),
          "FormData serializes and decodes fields and File values");

    CHECK(jsdom_eval(j,
          "var madeResponse=new Response('hello',{status:202,"
          " statusText:'Accepted',headers:{'X-Made':'yes'}});"
          "if(!(madeResponse instanceof Response) ||"
          " madeResponse.status!==202 || madeResponse.statusText!=='Accepted' ||"
          " madeResponse.url!=='' || madeResponse.type!=='default' ||"
          " madeResponse.redirected ||"
          " madeResponse.headers.get('content-type')!=="
          " 'text/plain;charset=UTF-8' ||"
          " madeResponse.headers.get('x-made')!=='yes')"
          " throw Error('Response init');"
          "var responseClone=madeResponse.clone();"
          "madeResponse.text().then(text=>{"
          " document.body.setAttribute('data-response-text',text);"
          "});"
          "responseClone.arrayBuffer().then(buffer=>{"
          " document.body.setAttribute('data-response-clone',"
          " new TextDecoder().decode(buffer));"
          "});"
          "var usedCloneFailed=false;"
          "try{madeResponse.clone();}catch(e){"
          " usedCloneFailed=e instanceof TypeError;"
          "}"
          "if(!usedCloneFailed) throw Error('used clone');"
          "Response.json({ok:true,count:3},{status:201,"
          " headers:{'X-JSON':'yes'}}).json().then(data=>{"
          " document.body.setAttribute('data-response-json',"
          " data.ok+'-'+data.count);"
          "});"
          "new Response(new Uint8Array([68,65,84,65]),{"
          " headers:{'Content-Type':'Application/Octet-Stream'}})"
          ".blob().then(blob=>blob.text().then(text=>{"
          " document.body.setAttribute('data-response-blob',"
          " blob.type+'-'+text);"
          "}));"
          "new Response(new Uint8Array([7,8,9])).bytes().then(bytes=>{"
          " document.body.setAttribute('data-response-bytes',"
          " bytes.length+'-'+bytes[0]+'-'+bytes[2]);"
          "});"
          "new Response('a=1&a=two+words&encoded=%21',{headers:{"
          " 'Content-Type':'application/x-www-form-urlencoded;charset=UTF-8'}})"
          ".formData().then(form=>{"
          " document.body.setAttribute('data-response-formdata',"
          " form.getAll('a').join('|')+'-'+form.get('encoded'));"
          "});"
          "new Response('not-form').formData().catch(reason=>{"
          " document.body.setAttribute('data-response-formdata-reject',"
          " reason instanceof TypeError?'yes':'no');"
          "});"
          "var redirectResponse=Response.redirect('../moved',307);"
          "if(redirectResponse.status!==307 || redirectResponse.ok ||"
          " redirectResponse.type!=='default' || redirectResponse.redirected ||"
          " redirectResponse.headers.get('location')!=="
          " 'https://example.test/moved') throw Error('Response redirect');"
          "var errorResponse=Response.error();"
          "if(errorResponse.status!==0 || errorResponse.ok ||"
          " errorResponse.type!=='error' || errorResponse.url!=='' ||"
          " errorResponse.headers.has('content-type'))"
          " throw Error('Response error');"
          "var redirectStatusFailed=false;"
          "try{Response.redirect('/bad',200);}"
          "catch(e){redirectStatusFailed=e instanceof RangeError;}"
          "var bodyStatusFailed=false;"
          "try{new Response('body',{status:204});}"
          "catch(e){bodyStatusFailed=e instanceof TypeError;}"
          "var responseNeedsNew=false;"
          "try{Response();}catch(e){responseNeedsNew=e instanceof TypeError;}"
          "if(!bodyStatusFailed || !responseNeedsNew ||"
          " !redirectStatusFailed)"
          " throw Error('Response validation');",
          "response-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "constructible Response, clone, and JSON factory");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "script-created Response Promise checkpoint");
    CHECK(dom_get_attr(doc->body, "data-response-text") &&
          !strcmp(dom_get_attr(doc->body, "data-response-text"), "hello") &&
          dom_get_attr(doc->body, "data-response-clone") &&
          !strcmp(dom_get_attr(doc->body, "data-response-clone"), "hello") &&
          dom_get_attr(doc->body, "data-response-json") &&
          !strcmp(dom_get_attr(doc->body, "data-response-json"), "true-3") &&
          dom_get_attr(doc->body, "data-response-blob") &&
          !strcmp(dom_get_attr(doc->body, "data-response-blob"),
                  "application/octet-stream-DATA") &&
          dom_get_attr(doc->body, "data-response-bytes") &&
          !strcmp(dom_get_attr(doc->body, "data-response-bytes"), "3-7-9") &&
          dom_get_attr(doc->body, "data-response-formdata") &&
          !strcmp(dom_get_attr(doc->body, "data-response-formdata"),
                  "1|two words-!") &&
          dom_get_attr(doc->body, "data-response-formdata-reject") &&
          !strcmp(dom_get_attr(doc->body,
                               "data-response-formdata-reject"), "yes"),
          "script-created Response bodies consume independently");

    CHECK(jsdom_eval(j,
          "var madeRequest=new Request('/submit',{method:'post',"
          " body:'a=1',headers:{Accept:'application/json','X-One':'1'}});"
          "if(!(madeRequest instanceof Request) ||"
          " madeRequest.url!=='https://example.test/submit' ||"
          " madeRequest.method!=='POST' || madeRequest.bodyUsed ||"
          " !(madeRequest.headers instanceof Headers) ||"
          " madeRequest.headers.get('content-type')!=="
          " 'text/plain;charset=UTF-8' ||"
          " !(madeRequest.signal instanceof AbortSignal) ||"
          " madeRequest.signal.aborted || madeRequest.cache!=='default' ||"
          " madeRequest.credentials!=='same-origin' ||"
          " madeRequest.destination!=='' || madeRequest.integrity!=='' ||"
          " madeRequest.mode!=='cors' || madeRequest.redirect!=='follow' ||"
          " madeRequest.referrer!=='about:client' ||"
          " madeRequest.referrerPolicy!=='' || madeRequest.keepalive ||"
          " madeRequest.isHistoryNavigation || madeRequest.isReloadNavigation)"
          " throw Error('Request shape');"
          "var requestCopy=madeRequest.clone();"
          "madeRequest.headers.set('x-one','changed');"
          "if(requestCopy.headers.get('x-one')!=='1')"
          " throw Error('Request clone headers');"
          "requestCopy.text().then(body=>{"
          " document.body.setAttribute('data-request-body',body);"
          "});"
          "var overridden=new Request(madeRequest,{method:'PUT',"
          " body:new Uint8Array([65,66]),headers:{'X-Two':'2'},"
          " mode:'same-origin',credentials:'include',cache:'no-store',"
          " redirect:'manual',referrer:'../source',"
          " referrerPolicy:'origin',integrity:'sha256-proof',"
          " keepalive:true});"
          "if(overridden.method!=='PUT' ||"
          " overridden.headers.has('x-one') ||"
          " overridden.headers.get('x-two')!=='2' ||"
          " overridden.mode!=='same-origin' ||"
          " overridden.credentials!=='include' ||"
          " overridden.cache!=='no-store' ||"
          " overridden.redirect!=='manual' ||"
          " overridden.referrer!=='https://example.test/source' ||"
          " overridden.referrerPolicy!=='origin' ||"
          " overridden.integrity!=='sha256-proof' ||"
          " !overridden.keepalive)"
          " throw Error('Request overrides');"
          "overridden.arrayBuffer().then(buffer=>{"
          " document.body.setAttribute('data-request-bytes',"
          " new TextDecoder().decode(buffer));"
          "});"
          "var formBody=new URLSearchParams({q:'hello world',page:2});"
          "var formRequest=new Request('/form',{method:'POST',body:formBody});"
          "if(formRequest.headers.get('content-type')!=="
          " 'application/x-www-form-urlencoded;charset=UTF-8')"
          " throw Error('URLSearchParams Request type');"
          "formRequest.text().then(body=>{"
          " document.body.setAttribute('data-request-form',body);"
          "});"
          "var formResponse=new Response(formBody);"
          "if(formResponse.headers.get('content-type')!=="
          " 'application/x-www-form-urlencoded;charset=UTF-8')"
          " throw Error('URLSearchParams Response type');"
          "new Request('/blob-reader',{method:'POST',body:'request blob',"
          " headers:{'Content-Type':'Text/Custom'}}).blob().then(blob=>{"
          " blob.text().then(text=>{"
          "  document.body.setAttribute('data-request-blob',"
          "  blob.type+'-'+text);"
          " });"
          "});"
          "new Request('/bytes-reader',{method:'POST',"
          " body:new Uint8Array([4,5,6])}).bytes().then(bytes=>{"
          " document.body.setAttribute('data-request-byte-reader',"
          " bytes.length+'-'+bytes[0]+'-'+bytes[2]);"
          "});"
          "new Request('/form-reader',{method:'POST',"
          " body:new URLSearchParams('q=hello+world&q=again')})"
          ".formData().then(form=>{"
          " document.body.setAttribute('data-request-formdata-reader',"
          " form.getAll('q').join('|'));"
          "});"
          "var getBodyFailed=false;"
          "try{new Request('/bad',{method:'GET',body:'x'});}"
          "catch(e){getBodyFailed=e instanceof TypeError;}"
          "var traceFailed=false;"
          "try{new Request('/bad',{method:'TRACE'});}"
          "catch(e){traceFailed=e instanceof TypeError;}"
          "var requestNeedsNew=false;"
          "try{Request('/bad');}"
          "catch(e){requestNeedsNew=e instanceof TypeError;}"
          "var cachedModeFailed=false;"
          "try{new Request('/bad',{cache:'only-if-cached',mode:'cors'});}"
          "catch(e){cachedModeFailed=e instanceof TypeError;}"
          "var noCorsMethodFailed=false;"
          "try{new Request('/bad',{mode:'no-cors',method:'PUT'});}"
          "catch(e){noCorsMethodFailed=e instanceof TypeError;}"
          "if(!getBodyFailed || !traceFailed || !requestNeedsNew ||"
          " !cachedModeFailed || !noCorsMethodFailed)"
          " throw Error('Request validation');",
          "request-api.js", err, sizeof(err)) == 0,
          err[0] ? err : "constructible Request, overrides, and cloning");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "script-created Request Promise checkpoint");
    CHECK(dom_get_attr(doc->body, "data-request-body") &&
          !strcmp(dom_get_attr(doc->body, "data-request-body"), "a=1") &&
          dom_get_attr(doc->body, "data-request-bytes") &&
          !strcmp(dom_get_attr(doc->body, "data-request-bytes"), "AB") &&
          dom_get_attr(doc->body, "data-request-form") &&
          !strcmp(dom_get_attr(doc->body, "data-request-form"),
                  "q=hello+world&page=2") &&
          dom_get_attr(doc->body, "data-request-blob") &&
          !strcmp(dom_get_attr(doc->body, "data-request-blob"),
                  "text/custom-request blob") &&
          dom_get_attr(doc->body, "data-request-byte-reader") &&
          !strcmp(dom_get_attr(doc->body, "data-request-byte-reader"),
                  "3-4-6") &&
          dom_get_attr(doc->body, "data-request-formdata-reader") &&
          !strcmp(dom_get_attr(doc->body,
                               "data-request-formdata-reader"),
                  "hello world|again"),
          "script-created Request bodies consume independently");

    CHECK(jsdom_eval(j,
          "var aborter=new AbortController();"
          "var signal=aborter.signal;"
          "if(signal.aborted || signal.reason!==undefined ||"
          " !(signal instanceof AbortSignal) ||"
          " !(signal instanceof EventTarget)) throw Error('initial signal');"
          "var abortEvents=0;"
          "var removedAbort=()=>{abortEvents+=100;};"
          "var keptAbort=e=>{"
          " if(!(e instanceof Event) || e.type!=='abort' || e.target!==signal ||"
          "    e.currentTarget!==signal) throw Error('abort event');"
          " abortEvents++;"
          "};"
          "signal.addEventListener('abort',removedAbort);"
          "signal.removeEventListener('abort',removedAbort);"
          "signal.addEventListener('abort',keptAbort);"
          "signal.addEventListener('abort',keptAbort);"
          "signal.onabort=()=>{abortEvents+=10;};"
          "var queuedAbort='pending';"
          "fetch('/must-not-run',{signal:signal}).catch(reason=>{"
          " queuedAbort=reason;"
          " document.body.setAttribute('data-abort-fetch',reason);"
          "});"
          "aborter.abort('cancelled');"
          "aborter.abort('ignored');"
          "if(!signal.aborted || signal.reason!=='cancelled' ||"
          " abortEvents!==11) throw Error('abort transition');"
          "var thrown=false;"
          "try{signal.throwIfAborted();}catch(reason){"
          " thrown=reason==='cancelled';"
          "}"
          "if(!thrown) throw Error('throwIfAborted');"
          "var defaultAborter=new AbortController();defaultAborter.abort();"
          "if(defaultAborter.signal.reason.name!=='AbortError')"
          " throw Error('default reason');"
          "var earlySignal=AbortSignal.abort('early');"
          "if(!earlySignal.aborted || earlySignal.reason!=='early')"
          " throw Error('static abort');"
          "fetch('/also-must-not-run',{signal:earlySignal}).catch(reason=>{"
          " document.body.setAttribute('data-abort-early',reason);"
          "});"
          "var ownerA=new AbortController();"
          "var ownerB=new AbortController();"
          "var composed=AbortSignal.any([ownerA.signal,ownerB.signal,"
          " ownerA.signal]);"
          "var composedEvents=0;"
          "composed.addEventListener('abort',()=>composedEvents++);"
          "fetch('/composed-must-not-run',{signal:composed}).catch(reason=>{"
          " document.body.setAttribute('data-abort-any',reason);"
          "});"
          "ownerB.abort('owner-b');"
          "if(!composed.aborted || composed.reason!=='owner-b' ||"
          " composedEvents!==1) throw Error('any propagation');"
          "var preComposed=AbortSignal.any([AbortSignal.abort('first'),"
          " AbortSignal.abort('second')]);"
          "var emptyComposed=AbortSignal.any([]);"
          "if(preComposed.reason!=='first' || emptyComposed.aborted)"
          " throw Error('any initial state');"
          "var timeoutSignal=AbortSignal.timeout(0);"
          "var timeoutEvents=0;"
          "timeoutSignal.onabort=()=>{"
          " timeoutEvents++;"
          " if(timeoutSignal.reason.name!=='TimeoutError')"
          "   throw Error('timeout reason');"
          "};"
          "fetch('/timeout-must-not-run',{signal:timeoutSignal})"
          ".catch(reason=>{"
          " document.body.setAttribute('data-abort-timeout',reason.name);"
          "});"
          "var negativeTimeout=false;"
          "try{AbortSignal.timeout(-1);}catch(e){"
          " negativeTimeout=e instanceof RangeError;"
          "}"
          "if(!negativeTimeout) throw Error('timeout range');"
          "var illegalSignal=false;"
          "try{new AbortSignal();}catch(e){illegalSignal=e instanceof TypeError;}"
          "var controllerNeedsNew=false;"
          "try{AbortController();}catch(e){"
          " controllerNeedsNew=e instanceof TypeError;"
          "}"
          "if(!illegalSignal || !controllerNeedsNew)"
          " throw Error('constructor rules');",
          "abort.js", err, sizeof(err)) == 0,
          err[0] ? err : "AbortSignal state, events, and fetch cancellation");
    CHECK(fetch_calls == 0,
          "aborted queued fetches do not reach the network host");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "aborted fetch Promise checkpoint");
    CHECK(jsdom_eval(j,
          "if(timeoutEvents!==1 || !timeoutSignal.aborted)"
          " throw Error('timeout event count');",
          "abort-after-pump.js", err, sizeof(err)) == 0,
          err[0] ? err : "timed AbortSignal dispatches exactly once");
    CHECK(dom_get_attr(doc->body, "data-abort-fetch") &&
          !strcmp(dom_get_attr(doc->body, "data-abort-fetch"), "cancelled") &&
          dom_get_attr(doc->body, "data-abort-early") &&
          !strcmp(dom_get_attr(doc->body, "data-abort-early"), "early") &&
          dom_get_attr(doc->body, "data-abort-any") &&
          !strcmp(dom_get_attr(doc->body, "data-abort-any"), "owner-b") &&
          dom_get_attr(doc->body, "data-abort-timeout") &&
          !strcmp(dom_get_attr(doc->body, "data-abort-timeout"),
                  "TimeoutError"),
          "manual, composed, and timed aborts reject with exact reasons");

    CHECK(jsdom_eval(j,
          "var arrowBase=4;"
          "var arrowAdd=(a,b)=>a+b+arrowBase;"
          "if(arrowAdd(2,3)!==9 || (()=>42)()!==42)"
          " throw Error('expression body');"
          "var arrowBlock=x=>{var y=x*2;return y+1;};"
          "if(arrowBlock(5)!==11) throw Error('block body');"
          "var arrowLexical={value:7,method:function(){"
          " var f=()=>this.value;"
          " return f.call({value:99});"
          "}};"
          "if(arrowLexical.method()!==7) throw Error('lexical this');"
          "var arrowArgs=function(x){return (()=>arguments[0])();};"
          "if(arrowArgs(11)!==11) throw Error('lexical arguments');"
          "var arrowNewFailed=false;"
          "try{new arrowAdd();}catch(e){"
          " arrowNewFailed=e instanceof TypeError;"
          "}"
          "if(!arrowNewFailed) throw Error('constructible');"
          "Promise.resolve(6).then(v=>v+1).then(v=>{"
          " document.body.setAttribute('data-arrow-promise',''+v);"
          "});",
          "arrows.js", err, sizeof(err)) == 0,
          err[0] ? err : "arrow function syntax and lexical bindings");

    CHECK(jsdom_eval(j,
          "let order='sync'; const expected=7;"
          "Promise.resolve(3).then(function(v){"
          " order='promise-'+v;"
          " return v+1;"
          "}).then(function(v){"
          " document.body.setAttribute('data-chain',order+'-'+v);"
          "});"
          "new Promise(function(resolve){resolve(expected);})"
          ".then(function(v){document.body.setAttribute('data-new',''+v);});"
          "Promise.reject('handled').catch(function(e){"
          " document.body.setAttribute('data-catch',e);"
          "});"
          "Promise.all([Promise.resolve(1),2,Promise.resolve(3)])"
          ".then(function(values){"
          " document.body.setAttribute('data-all',values.join('-'));"
          "});"
          "Promise.race([Promise.resolve('winner'),"
          " Promise.resolve('later')]).then(function(value){"
          " document.body.setAttribute('data-race',value);"
          "});"
          "Promise.resolve('kept').finally(function(){"
          " document.body.setAttribute('data-finally','ran');"
          " return Promise.resolve('cleanup');"
          "}).then(function(value){"
          " document.body.setAttribute('data-final-value',value);"
          "});"
          "Promise.reject('original').finally(function(){return 9;})"
          ".catch(function(reason){"
          " document.body.setAttribute('data-final-reject',reason);"
          "});"
          "var wasmBytes=[0,97,115,109,1,0,0,0,"
          "1,7,1,96,2,127,127,1,127,"
          "3,2,1,0,7,7,1,3,97,100,100,0,0,"
          "10,9,1,7,0,32,0,32,1,106,11];"
          "if(!WebAssembly.validate(wasmBytes) ||"
          " WebAssembly.validate([0,1,2])) throw Error('wasm validate');"
          "var wasmModule=new WebAssembly.Module(wasmBytes);"
          "var wasmInstance=new WebAssembly.Instance(wasmModule,{});"
          "if(typeof Module!=='undefined' || typeof Instance!=='undefined')"
          " throw Error('wasm constructor leaked');"
          "if(!(wasmModule instanceof WebAssembly.Module) ||"
          " !(wasmInstance instanceof WebAssembly.Instance))"
          " throw Error('wasm prototype');"
          "if(wasmInstance.exports.add(20,22)!==42)"
          " throw Error('wasm execute');"
          "WebAssembly.instantiate(wasmModule).then(function(instance){"
          " document.body.setAttribute('data-wasm',"
          "   ''+instance.exports.add(7,8));"
          "});"
          "var wasmResponse;"
          "fetch('/module.wasm').then(function(response){"
          " wasmResponse=response;"
          " return response.arrayBuffer();"
          "}).then(function(buffer){"
          " document.body.setAttribute('data-buffer',''+buffer.byteLength);"
          " return WebAssembly.instantiate(buffer);"
          "}).then(function(pair){"
          " document.body.setAttribute('data-wasm-fetch',"
          "   ''+pair.instance.exports.add(9,10));"
          " if(!wasmResponse.bodyUsed) throw Error('bodyUsed');"
          "});"
          "var apiRequest=new Request('/api/data',{method:'POST',body:'q=1',"
          " headers:{Accept:'application/json','X-Kestrel':'runtime'}});"
          "fetch(apiRequest)"
          ".then(function(response){"
          " if (!(response instanceof Response) ||"
          " !response.ok || response.status!==201 ||"
          " response.type!=='basic' || !response.redirected)"
          " throw Error('status');"
          " if (!(response.headers instanceof Headers) ||"
          " response.headers.get('content-type')!=='application/json')"
          "   throw Error('headers');"
          " return response.json();"
          "}).then(function(data){"
          " document.body.setAttribute('data-fetch',"
          "   data.message+'-'+data.count);"
          "});"
          "if(!apiRequest.bodyUsed) throw Error('fetch Request bodyUsed');"
          "if(order!=='sync') throw Error('promise ran synchronously');",
          "async.js", err, sizeof(err)) == 0,
          err[0] ? err : "register promises and fetch");
    CHECK(!dom_get_attr(doc->body, "data-chain"),
          "promise callbacks wait for checkpoint");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "promise/fetch checkpoint");
    CHECK(dom_get_attr(doc->body, "data-arrow-promise") &&
          !strcmp(dom_get_attr(doc->body, "data-arrow-promise"), "7"),
          "arrow functions compose with Promise reactions");
    CHECK(dom_get_attr(doc->body, "data-chain") &&
          !strcmp(dom_get_attr(doc->body, "data-chain"), "promise-3-4"),
          "Promise chain and microtask order");
    CHECK(dom_get_attr(doc->body, "data-new") &&
          !strcmp(dom_get_attr(doc->body, "data-new"), "7"),
          "Promise constructor resolver");
    CHECK(dom_get_attr(doc->body, "data-catch") &&
          !strcmp(dom_get_attr(doc->body, "data-catch"), "handled"),
          "Promise rejection catch");
    CHECK(dom_get_attr(doc->body, "data-all") &&
          !strcmp(dom_get_attr(doc->body, "data-all"), "1-2-3"),
          "Promise.all preserves input order");
    CHECK(dom_get_attr(doc->body, "data-race") &&
          !strcmp(dom_get_attr(doc->body, "data-race"), "winner"),
          "Promise.race settles from the first reaction");
    CHECK(dom_get_attr(doc->body, "data-finally") &&
          !strcmp(dom_get_attr(doc->body, "data-finally"), "ran") &&
          dom_get_attr(doc->body, "data-final-value") &&
          !strcmp(dom_get_attr(doc->body, "data-final-value"), "kept"),
          "Promise.finally waits and preserves fulfillment");
    CHECK(dom_get_attr(doc->body, "data-final-reject") &&
          !strcmp(dom_get_attr(doc->body, "data-final-reject"), "original"),
          "Promise.finally preserves rejection");
    CHECK(dom_get_attr(doc->body, "data-wasm") &&
          !strcmp(dom_get_attr(doc->body, "data-wasm"), "15"),
          "WebAssembly validates, instantiates, and executes i32 MVP code");
    CHECK(dom_get_attr(doc->body, "data-buffer") &&
          !strcmp(dom_get_attr(doc->body, "data-buffer"), "41") &&
          dom_get_attr(doc->body, "data-wasm-fetch") &&
          !strcmp(dom_get_attr(doc->body, "data-wasm-fetch"), "19"),
          "fetch arrayBuffer feeds WebAssembly.instantiate");
    CHECK(fetch_calls == 2, "fetch host called twice");
    CHECK(dom_get_attr(doc->body, "data-fetch") &&
          !strcmp(dom_get_attr(doc->body, "data-fetch"), "FETCH-OK-2"),
          "fetch Response.json Promise chain");
    CHECK(jsdom_eval(j,
          "if(!navigator.sendBeacon('/beacon','BEACON'))"
          " throw Error('beacon queue');"
          "if(navigator.sendBeacon('/beacon',new Uint8Array(65537)))"
          " throw Error('oversized beacon accepted');",
          "beacon.js", err, sizeof(err)) == 0,
          err[0] ? err : "navigator.sendBeacon queues bounded POST");
    CHECK(jsdom_pump(j, err, sizeof(err)) > 0,
          err[0] ? err : "sendBeacon event-loop delivery");
    CHECK(beacon_calls == 1,
          "sendBeacon delivers once and rejects oversized payload");

    CHECK(jsdom_eval(j,
          "localStorage.clear();sessionStorage.clear();"
          "if(localStorage.getItem('missing')!==null) throw Error('null');"
          "localStorage.setItem('theme','dark');"
          "localStorage.setItem('count',3);"
          "sessionStorage.setItem('draft','yes');"
          "if(localStorage.length!==2 || sessionStorage.length!==1)"
          " throw Error('length');"
          "if(localStorage.key(0)===null || localStorage.key(2)!==null)"
          " throw Error('key');"
          "localStorage.removeItem('count');"
          "if(localStorage.getItem('theme')!=='dark' ||"
          " localStorage.getItem('count')!==null) throw Error('items');",
          "storage.js", err, sizeof(err)) == 0,
          err[0] ? err : "Web Storage operations");
    CHECK(web_storage_length(local_store, "https://example.test") == 1 &&
          !strcmp(web_storage_get(local_store, "https://example.test",
                                  "theme"), "dark"),
          "localStorage is origin partitioned");
    CHECK(web_storage_length(session_store, "https://example.test") == 1,
          "sessionStorage uses runtime service");
    storage_blob = web_storage_export(local_store, &storage_blob_len);
    roundtrip_store = web_storage_new(4096, 64);
    CHECK(storage_blob != 0 && roundtrip_store != 0 &&
          web_storage_import(roundtrip_store, storage_blob,
                             storage_blob_len) == WEB_STORAGE_OK &&
          !strcmp(web_storage_get(roundtrip_store, "https://example.test",
                                  "theme"), "dark"),
          "storage persistence round trip");
    CHECK(web_storage_import(roundtrip_store, "broken", 6) ==
              WEB_STORAGE_BAD_DATA &&
          !strcmp(web_storage_get(roundtrip_store, "https://example.test",
                                  "theme"), "dark"),
          "malformed storage import is transactional");
    free(storage_blob);
    web_storage_free(roundtrip_store);

    jsdom_free(j);
    dom_document_free(doc);

    doc = html_parse_document("<html><body></body></html>", 26);
    cfg.url = "https://example.test/other";
    cfg.base_url = 0;
    j = jsdom_new(doc, &cfg);
    CHECK(j != 0 && jsdom_eval(j,
          "if(localStorage.getItem('theme')!=='dark' ||"
          " sessionStorage.getItem('draft')!=='yes')"
          " throw Error('runtime persistence');",
          "storage-same-origin.js", err, sizeof(err)) == 0,
          err[0] ? err : "storage survives same-runtime navigation");
    jsdom_free(j);
    dom_document_free(doc);

    doc = html_parse_document("<html><body></body></html>", 26);
    cfg.url = "https://other.test/";
    j = jsdom_new(doc, &cfg);
    CHECK(j != 0 && jsdom_eval(j,
          "if(localStorage.length!==0 || sessionStorage.length!==0 ||"
          " localStorage.getItem('theme')!==null)"
          " throw Error('origin isolation');",
          "storage-other-origin.js", err, sizeof(err)) == 0,
          err[0] ? err : "storage isolates origins");
    jsdom_free(j);
    dom_document_free(doc);
    web_storage_free(session_store);
    web_storage_free(local_store);
    test_websocket_features();
    test_wave5b_features();
    test_wave8b_features();
    printf("%d passed, %d failed\n", checks - failures, failures);
    return failures ? 1 : 0;
}
