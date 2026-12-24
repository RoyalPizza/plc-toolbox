"""Fake adapter web servers for enip-scan-tests --web, on 127.0.0.1 (login: admin / secret).

  8081  no login, frames     8082  Basic login     8083  Digest login
  8084  wants a password change     8085  login form     8086  redirects to https

Also on the fake_aentr.py adapters, port 8080: 127.0.0.2 Digest, .3 password change, .4 Basic,
.8 no login.

Every request is printed. A request for a configuration page, or anything but GET, prints BAD.
"""

import base64
import hashlib
import http.server
import re
import socketserver
import threading

USER, PASSWORD, REALM, NONCE = "admin", "secret", "1734-AENTR", "abc123"
FRAMES = '<html><frameset><frame src="menu.htm"><frame src="home.htm"></frameset></html>'
MENU = ('<a href="diag/overview.asp">Diagnostic Overview</a> <a href="p9.htm">Configuration</a>'
        '<a href="/reset.htm">x</a> <a href="http://www.ab.com/">ab.com</a><img src="logo.gif">')
OVERVIEW = """<table><tr><td>CIP Connection Statistics</td></tr>
<tr><td>Current CIP MSG Connections</td><td>1</td></tr>
<tr><td>CIP MSG Connection Limit</td><td>6</td></tr>
<tr><td>Max MSG Connections Observed</td><td>3</td></tr>
<tr><td>Current CIP I/O Connections</td><td>12</td></tr>
<tr><td>CIP I/O Connection Limit</td><td>20</td></tr>
<tr><td>Max I/O Connections Observed</td><td>14</td></tr></table>"""
OVERVIEW += """<tr><td>CPU Utilization</td><td id="cpu"><div>2.1%</div></td></tr>
<tr><td>Module Uptime</td><td><div id="uptime">03h:41m:38s</div></td></tr>"""
LOGIN = """<html><head><script src="login.js"></script></head><body>
<input name="username" id="username" type="text">
<input name="password" id="newpwd1" type="password"><div id="loginButton2"></div></body></html>"""
LOGIN_SCRIPT = """function a() {}
function login() {
  var request = new XMLHttpRequest();
  request.open("POST", "/made-up-login", true);
  request.send("username=" + username.value);
}
"""
PAGES = {"/": FRAMES, "/menu.htm": MENU, "/home.htm": "<p>Home</p>",
         "/diag/overview.asp": OVERVIEW}


def md5(text):
    return hashlib.md5(text.encode()).hexdigest()


def digest_ok(header, method):
    fields = {key: quoted or plain for key, quoted, plain in
              re.findall(r'(\w+)=(?:"([^"]*)"|([^\s,]+))', header)}
    first = md5(f"{USER}:{REALM}:{PASSWORD}")
    second = md5(f"{method}:{fields.get('uri')}")
    middle = f"{NONCE}:{fields.get('nc')}:{fields.get('cnonce')}:{fields.get('qop')}"
    return fields.get("response") == md5(f"{first}:{middle}:{second}")


class Server(http.server.ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer looks its own name up here, which takes seconds per address.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address


class Handler(http.server.BaseHTTPRequestHandler):
    def reply(self, status, body, headers=()):
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body.encode())

    def do_GET(self):
        port = self.server.kind
        login = self.headers.get("Authorization", "")
        if self.path in ("/p9.htm", "/reset.htm"):
            print("BAD", port, self.path, flush=True)
        if port == 8082:
            good = "Basic " + base64.b64encode(f"{USER}:{PASSWORD}".encode()).decode()
            if login != good:
                print(port, self.path, "wrong login" if login else "no login", flush=True)
                return self.reply(401, "", [("WWW-Authenticate", f'Basic realm="{REALM}"')])
        if port == 8083 and not digest_ok(login, "GET"):
            print(port, self.path, "wrong login" if login else "no login", flush=True)
            return self.reply(401, "", [("WWW-Authenticate",
                              f'Digest realm="{REALM}", nonce="{NONCE}", qop="auth"')])
        print(port, self.path, "ok", flush=True)
        if port == 8084:
            return self.reply(200, "<form>New <input type=password><input type=password></form>")
        if port == 8085:
            # As a real 1734-AENTR: every page leads to a login page driven by a script.
            pages = {"/login.html": LOGIN, "/login.js": LOGIN_SCRIPT}
            if self.path in pages:
                return self.reply(200, pages[self.path])
            return self.reply(302, "", [("Location", "/login.html")])
        if port == 8086:
            return self.reply(302, "", [("Location", "https://127.0.0.1/")])
        page = PAGES.get(self.path)
        return self.reply(200 if page else 404, page or "")

    def do_POST(self):
        print("BAD POST", self.path, flush=True)
        self.reply(405, "")

    def log_message(self, *arguments):
        pass


def main():
    places = [("127.0.0.1", port, port) for port in range(8081, 8087)]
    places += [("127.0.0.2", 8080, 8083), ("127.0.0.3", 8080, 8084), ("127.0.0.4", 8080, 8082),
               ("127.0.0.8", 8080, 8081)]
    for ip, port, kind in places:
        server = Server((ip, port), Handler)
        server.kind = kind
        threading.Thread(target=server.serve_forever, daemon=True).start()
    print("fake web servers on 127.0.0.1:8081-8086. Ctrl+C stops.", flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
