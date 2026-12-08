"""webproxy: real web pages for VXOS.

VXOS speaks plain HTTP over its own TCP stack, but nearly every site is
HTTPS now, and real pages are megabytes of scripts and styles. So the
Internet app asks the spgk server for /fetch?url=..., and this module
does the heavy lifting on the host:

  * fetches the page (HTTPS, redirects, gzip, cookies for the session)
  * keeps only what VXOS's renderer draws: text, headings, links, lists,
    tables, forms, images (as their alt text) -- scripts, styles, svg,
    hidden and navigation-only junk are dropped
  * makes every link and form action absolute, so VXOS never has to
    guess what "../a.html" means
  * turns the text into plain ASCII (the VXOS font has no accents yet)
  * starts the page with <!--vxos-url:FINAL--> (where redirects ended)

Anything that is not a web page comes back as a download:
"VXOSDL1\\n<filename>\\n" followed by the file's bytes.
"""
import gzip
import html
import http.cookiejar
import re
import unicodedata
import urllib.parse
import urllib.request
import zlib
from html.parser import HTMLParser

MAX_FETCH = 4 * 1024 * 1024        # what we pull from the web
MAX_PAGE = 600 * 1024              # what we send to VXOS
# an honest name: sites like Wikipedia turn away browsers that pretend
UA = ("VXOS-Internet/2.2 (hobby operating system web browser; "
      "https://github.com/BLUEBOXSURPRISE/VXOS)")

try:                                   # Windows' store can miss CAs
    import ssl
    import certifi
    _tls = ssl.create_default_context(cafile=certifi.where())
except Exception:
    _tls = None
_jar = http.cookiejar.CookieJar()
_opener = urllib.request.build_opener(
    urllib.request.HTTPCookieProcessor(_jar),
    urllib.request.HTTPSHandler(context=_tls))

# tags VXOS lays out (anything else: dropped, its text kept)
KEEP = {
    "a", "p", "br", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "li",
    "b", "strong", "i", "em", "u", "pre", "code", "blockquote", "hr",
    "table", "tr", "td", "th", "div", "img", "form", "input", "textarea",
    "button", "title", "center", "dl", "dt", "dd", "small", "label",
    "caption", "figcaption", "select", "option",
}
# block-ish tags we fold into <div> so line breaks survive
AS_DIV = {
    "section", "article", "header", "footer", "main", "aside", "nav",
    "figure", "address", "details", "summary", "fieldset", "legend",
    "tbody", "thead", "tfoot", "menu",
}
# everything inside these goes, text included
DROP = {
    "script", "style", "noscript", "svg", "template", "iframe", "object",
    "embed", "canvas", "math", "video", "audio", "map", "nav",
}
VOID = {"br", "hr", "img", "input", "meta", "link", "area", "base", "col",
        "embed", "param", "source", "track", "wbr"}
ATTRS = {
    "a": ("href",), "img": ("alt", "width", "height"),
    "form": ("action", "method"), "input": ("type", "name", "value",
                                           "placeholder", "checked"),
    "textarea": ("name", "placeholder"), "button": ("type", "name", "value"),
    "td": ("colspan",), "th": ("colspan",), "p": ("align",),
    "div": ("align",), "option": ("value", "selected"),
    "select": ("name",),
}

PUNCT = {
    "‘": "'", "’": "'", "‚": "'", "‛": "'",
    "“": '"', "”": '"', "„": '"', "′": "'",
    "–": "-", "—": "--", "―": "--", "−": "-",
    "…": "...", "•": "*", "·": "*", " ": " ",
    " ": " ", "​": "", "‎": "", "‏": "", "­": "",
    "©": "(c)", "®": "(R)", "™": "(TM)", "°": " deg",
    "×": "x", "÷": "/", "→": "->", "←": "<-",
    "½": "1/2", "¼": "1/4", "¾": "3/4", "€": "EUR",
    "£": "GBP", "¥": "JPY", "ß": "ss", "æ": "ae",
    "Æ": "AE", "œ": "oe", "ø": "o", "Ø": "O",
    "ł": "l", "Ł": "L", "²": "2", "³": "3",
    "¹": "1", "≤": "<=", "≥": ">=", "≠": "!=",
    "«": "<<", "»": ">>", "‹": "<", "›": ">",
    "▶": ">", "▼": "v", "✓": "v", "✕": "x",
}


def to_ascii(s):
    out = []
    for ch in s:
        if ord(ch) < 128:
            out.append(ch)
            continue
        if ch in PUNCT:
            out.append(PUNCT[ch])
            continue
        d = unicodedata.normalize("NFKD", ch)
        base = "".join(c for c in d if ord(c) < 128)
        out.append(base if base else "?")
    return "".join(out)


def _hidden(tag, attrs):
    a = dict(attrs)
    if "hidden" in a or a.get("aria-hidden") == "true":
        return True
    st = (a.get("style") or "").replace(" ", "").lower()
    if "display:none" in st or "visibility:hidden" in st:
        return True
    if tag in ("html", "body", "main"):
        return False                   # their classes are page-wide flags
    cls = (a.get("class") or "").lower()
    toks = cls.split()
    for junk in ("mw-editsection", "navbox", "noprint", "mw-jump-link",
                 "cookie", "visually-hidden", "sr-only", "screen-reader"):
        if any(t == junk or t.startswith(junk + "-") for t in toks):
            return True
    if a.get("role") in ("navigation", "banner", "search", "dialog"):
        return True
    for junk in ("vector-header", "vector-menu", "vector-column-start",
                 "vector-page-toolbar", "vector-dropdown", "mw-footer",
                 "vector-sticky", "mw-portlet", "catlinks", "vector-pinnable"):
        if any(t == junk or t.startswith(junk + "-") for t in toks):
            return True
    return False


class Cleaner(HTMLParser):
    def __init__(self, base):
        super().__init__(convert_charrefs=True)
        self.base = base
        self.out = []
        self.stack = []          # (tag, dropping)
        self.drop = 0            # > 0: inside something we throw away
        self.in_head = False
        self.title = ""
        self.in_title = False
        self.pre = 0

    def _abs(self, u):
        u = (u or "").strip()
        if not u or u.startswith(("javascript:", "data:")):
            return ""
        return urllib.parse.urljoin(self.base, u)

    def handle_starttag(self, tag, attrs):
        if tag == "head":
            self.in_head = True
        if tag == "title":
            self.in_title = True
            return
        if tag == "base":
            href = dict(attrs).get("href")
            if href:
                self.base = urllib.parse.urljoin(self.base, href)
        dropping = (tag in DROP or self.in_head or _hidden(tag, attrs))
        if tag not in VOID:
            self.stack.append((tag, dropping))
            if dropping:
                self.drop += 1
        if self.drop or (dropping and tag in VOID):
            return
        if tag in AS_DIV:
            tag = "div"
        if tag not in KEEP:
            return
        if tag == "pre":
            self.pre += 1
        keep = []
        for k, v in attrs:
            if k not in ATTRS.get(tag, ()):
                continue
            if v is None:
                v = k
            if (tag == "a" and k == "href") or (tag == "form" and k == "action"):
                v = self._abs(v)
                if not v:
                    continue
            keep.append(f' {k}="{html.escape(to_ascii(v), quote=True)}"')
        if tag == "form" and not any(" action=" in k for k in keep):
            keep.append(f' action="{html.escape(self.base, quote=True)}"')
        self.out.append(f"<{tag}{''.join(keep)}>")

    def handle_startendtag(self, tag, attrs):
        self.handle_starttag(tag, attrs)
        if tag not in VOID:
            self.handle_endtag(tag)

    def handle_endtag(self, tag):
        if tag == "head":
            self.in_head = False
        if tag == "title":
            self.in_title = False
            return
        if tag in VOID:
            return
        # pop back to the matching open tag (bad HTML: be forgiving)
        if not any(t == tag for t, _ in self.stack):
            return
        while self.stack:
            t, dropping = self.stack.pop()
            if dropping:
                self.drop -= 1
            if t == tag:
                break
        if self.drop:
            return
        if tag in AS_DIV:
            tag = "div"
        if tag in KEEP:
            if tag == "pre":
                self.pre = max(0, self.pre - 1)
            self.out.append(f"</{tag}>")

    def handle_data(self, data):
        if self.in_title:
            self.title += data
            return
        if self.drop or self.in_head:
            return
        text = to_ascii(data)
        if not self.pre:
            text = re.sub(r"\s+", " ", text)
        self.out.append(html.escape(text, quote=False))


def _decode(raw, ctype):
    m = re.search(r"charset=([\w-]+)", ctype or "", re.I)
    if not m:
        m = re.search(rb'<meta[^>]+charset=["\']?([\w-]+)', raw[:4096], re.I)
        enc = m.group(1).decode() if m else "utf-8"
    else:
        enc = m.group(1)
    try:
        return raw.decode(enc, "replace")
    except LookupError:
        return raw.decode("utf-8", "replace")


def clean_page(text, url):
    c = Cleaner(url)
    try:
        c.feed(text)
        c.close()
    except Exception:
        pass
    body = "".join(c.out)
    body = re.sub(r"(<div>\s*</div>)+", "", body)
    title = html.escape(to_ascii(c.title.strip())[:120], quote=False)
    page = (f"<!--vxos-url:{c.base}-->\n<html><head><title>{title}</title>"
            f"</head><body>{body}</body></html>")
    data = page.encode("ascii", "replace")
    if len(data) > MAX_PAGE:
        cut = data[:MAX_PAGE]
        data = cut + (b"<hr><p><b>VXOS: the rest of this page was too long "
                      b"to show.</b></p>")
    return data


def _download(raw, url):
    name = urllib.parse.unquote(urllib.parse.urlparse(url).path.rsplit("/", 1)[-1])
    name = re.sub(r"[^A-Za-z0-9._ ()-]", "_", name)[:60] or "download"
    return b"VXOSDL1\n" + name.encode() + b"\n" + raw


def fetch(url, post=None):
    """url -> bytes for VXOS (a cleaned page, plain text or a download)."""
    if not re.match(r"^[a-z]+://", url, re.I):
        url = "http://" + url
    data = post.encode() if post is not None else None
    req = urllib.request.Request(url, data=data, headers={
        "User-Agent": UA,
        "Accept": "text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.5",
        "Accept-Language": "en-GB,en;q=0.8",
        "Accept-Encoding": "gzip, deflate",
    })
    try:
        with _opener.open(req, timeout=15) as r:
            raw = r.read(MAX_FETCH)
            final = r.geturl()
            ctype = r.headers.get("Content-Type", "")
            enc = (r.headers.get("Content-Encoding") or "").lower()
    except urllib.error.HTTPError as e:
        raw = e.read(MAX_FETCH) if e.fp else b""
        final = e.geturl() or url
        ctype = e.headers.get("Content-Type", "") if e.headers else ""
        enc = (e.headers.get("Content-Encoding") or "").lower() if e.headers else ""
        if not raw:
            return error_page(url, f"the site answered {e.code} {e.reason}")
    except Exception as e:
        return error_page(url, str(e))
    try:
        if enc == "gzip":
            raw = gzip.decompress(raw)
        elif enc == "deflate":
            raw = zlib.decompress(raw)
    except Exception:
        pass
    kind = ctype.split(";")[0].strip().lower()
    if kind in ("text/html", "application/xhtml+xml") or (
            not kind and raw.lstrip()[:15].lower().startswith((b"<!doctype", b"<html"))):
        return clean_page(_decode(raw, ctype), final)
    if kind.startswith("text/") or kind in ("application/json",
                                            "application/xml"):
        text = to_ascii(_decode(raw, ctype))
        return (f"<!--vxos-url:{final}-->\n<html><head><title>"
                f"{html.escape(final.rsplit('/', 1)[-1])}</title></head><body>"
                f"<pre>{html.escape(text[:MAX_PAGE])}</pre></body></html>"
                ).encode("ascii", "replace")
    return _download(raw, final)


def error_page(url, why):
    return (f"<!--vxos-url:{url}-->\n<html><head><title>Can't open this page"
            f"</title></head><body><h1>Can't open this page</h1>"
            f"<p>VXOS couldn't load <b>{html.escape(to_ascii(url))}</b>.</p>"
            f"<p>{html.escape(to_ascii(why))}</p>"
            f"<p>Check the address, or try searching for it instead.</p>"
            f"</body></html>").encode("ascii", "replace")


def ddg_results(q):
    """Real web results from DuckDuckGo's plain-HTML page. [] on trouble."""
    try:
        req = urllib.request.Request(
            "https://html.duckduckgo.com/html/?" + urllib.parse.urlencode({"q": q}),
            headers={"User-Agent": UA})
        with _opener.open(req, timeout=8) as r:
            page = r.read(MAX_FETCH).decode("utf-8", "replace")
    except Exception:
        return []
    out = []
    for m in re.finditer(
            r'<a[^>]+class="result__a"[^>]+href="([^"]+)"[^>]*>(.*?)</a>(.*?)'
            r'(?=<a[^>]+class="result__a"|$)', page, re.S):
        href, title, rest = m.group(1), m.group(2), m.group(3)
        if "uddg=" in href:
            href = urllib.parse.unquote(href.split("uddg=")[1].split("&")[0])
        if href.startswith("//"):
            href = "https:" + href
        if "duckduckgo.com/y.js" in href:
            continue                       # adverts
        sm = re.search(r'class="result__snippet"[^>]*>(.*?)</a>', rest, re.S)
        strip = lambda s: html.unescape(re.sub(r"<[^>]+>", "", s)).strip()
        out.append((href, strip(title), strip(sm.group(1)) if sm else ""))
        if len(out) >= 10:
            break
    return out
