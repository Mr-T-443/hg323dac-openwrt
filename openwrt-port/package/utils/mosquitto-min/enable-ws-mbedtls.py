#!/usr/bin/env python3
"""Enable WebSockets via libwebsockets-mbedtls on OpenWrt's mosquitto-nossl variant.

Keeps OpenWrt builds strictly OpenSSL-free by linking mosquitto-nossl (v2.0.x)
against libwebsockets-mbedtls (reusing libmbedtls21 already on the router),
disabling unused broker extras (cJSON, SRV, SOCKS5, plugins, apps, clients,
TLS-PSK, EC), and guarding LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT behind
#ifdef WITH_TLS so non-TLS WebSocket builds never initialize SSL globally.
Idempotent: safe to run repeatedly on cached feeds.
"""
import pathlib
import re
import sys

WS_PATCH_NAME = "900-skip-lws-ssl-global-init-no-tls.patch"
WS_PATCH_CONTENT = """--- a/src/websockets.c
+++ b/src/websockets.c
@@ -724,9 +724,9 @@ void mosq_websockets_init(struct mosquitto__listener *listener, const struct mos
 \tif(listener->require_certificate){
 \t\tinfo.options |= LWS_SERVER_OPTION_REQUIRE_VALID_OPENSSL_CLIENT_CERT;
 \t}
+\tinfo.options |= LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
 #endif
 
-\tinfo.options |= LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
 \tif(listener->socket_domain == AF_INET){
 \t\tinfo.options |= LWS_SERVER_OPTION_DISABLE_IPV6;
 \t}
"""


def patch_dependencies(src: str, mk_path: pathlib.Path) -> str:
    # Match only the broker variant, including an empty definition.
    nossl_pat = re.compile(
        r"(^define Package/mosquitto-nossl$(?:(?!^define ).)*?)(\nendef$)",
        re.S | re.M,
    )
    m = nossl_pat.search(src)
    if not m:
        raise SystemExit(f"unexpected mosquitto Makefile: missing Package/mosquitto-nossl in {mk_path}")
    block = m.group(1)
    active = "\n".join(line.partition("#")[0] for line in block.splitlines())
    active = active.replace("\\\n", " ")
    if re.search(r"(?i)^\s*DEPENDS[^\n]*openssl", active, re.M):
        raise SystemExit(f"unexpected OpenSSL dependency in mosquitto-nossl in {mk_path}")
    if not re.search(r"^\s*DEPENDS[^\n]*\+libwebsockets-mbedtls(?:\s|$)", active, re.M):
        block += "\n    DEPENDS+= +libwebsockets-mbedtls"
    if not re.search(r"^\s*CONFLICTS[^\n]*\bmosquitto-ssl\b", active, re.M):
        block += "\n    CONFLICTS+= mosquitto-ssl"
    return src[:m.start(1)] + block + src[m.end(1):]


def patch_makefile(mk_path: pathlib.Path) -> None:
    if not mk_path.is_file():
        raise SystemExit(f"mosquitto Makefile not found: {mk_path}")
    orig = mk_path.read_text()
    src = patch_dependencies(orig, mk_path)

    # 2. Flip nossl CMake options to enable WebSockets without TLS/OpenSSL and drop unused extras.
    old_nossl_cmake = "CMAKE_OPTIONS += -DWITH_TLS=OFF -DWITH_WEBSOCKETS=OFF"
    prev_nossl_cmake = (
        "CMAKE_OPTIONS += -DWITH_TLS=OFF -DWITH_WEBSOCKETS=ON "
        "-DWITH_CJSON=OFF -DWITH_SRV=OFF -DWITH_SOCKS=OFF "
        "-DWITH_PLUGINS=OFF -DWITH_APPS=OFF -DWITH_CLIENTS=OFF"
    )
    new_nossl_cmake = prev_nossl_cmake + " -DWITH_TLS_PSK=OFF -DWITH_EC=OFF"
    # Only accept one active assignment. A comment or trailing override is unsafe.
    options = list(re.finditer(r"^[ \t]*(CMAKE_OPTIONS \+= -DWITH_TLS=OFF[^\n]*)", src, re.M))
    if len(options) != 1:
        raise SystemExit(f"expected one nossl CMAKE_OPTIONS in {mk_path}")
    option = options[0]
    if option[1].strip() not in (old_nossl_cmake, prev_nossl_cmake, new_nossl_cmake):
        raise SystemExit(f"unexpected nossl CMAKE_OPTIONS in {mk_path}")
    src = src[:option.start(1)] + new_nossl_cmake + src[option.end(1):]

    if src != orig:
        mk_path.write_text(src)
        print(f"patched {mk_path}: enabled WebSockets (libwebsockets-mbedtls) on mosquitto-nossl (no TLS/PSK/EC)")
    else:
        print(f"already patched: {mk_path}")

    # 3. Install OpenWrt quilt patch moving LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT inside #ifdef WITH_TLS.
    patch_dir = mk_path.parent / "patches"
    patch_dir.mkdir(exist_ok=True)
    patch_file = patch_dir / WS_PATCH_NAME
    if not patch_file.is_file() or patch_file.read_text() != WS_PATCH_CONTENT:
        patch_file.write_text(WS_PATCH_CONTENT)
        print(f"wrote {patch_file}")
    else:
        print(f"already up to date: {patch_file}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} <path/to/feeds/packages/net/mosquitto/Makefile>")
    patch_makefile(pathlib.Path(sys.argv[1]))
