#!/usr/bin/env bash
#
# nginx learning demo: build stock nginx -> observe -> build with the
# hello_learning module -> observe the difference.
#
# Usage (inside WSL, from the nginx source root):
#     bash learning/demo.sh
#
# Environment:
#     PREFIX   install dir (default: $HOME/nginx-learn)
#     PORT     only used for messages; the port is set in learning/conf

set -euo pipefail

SRC=$(cd "$(dirname "$0")/.." && pwd)
PREFIX=${PREFIX:-$HOME/nginx-learn}
JOBS=$(nproc 2>/dev/null || echo 2)
NGINX="$PREFIX/sbin/nginx"

cd "$SRC"

step() { printf '\n\033[1;36m==== %s ====\033[0m\n' "$*"; }

EXTRA=()
if [ ! -f /usr/include/pcre2.h ] && [ ! -f /usr/include/pcre.h ]; then
    echo "[!] PCRE headers not found (apt package libpcre2-dev)."
    echo "    Building with --without-http_rewrite_module (no rewrite/return/regex)."
    EXTRA+=(--without-http_rewrite_module)
fi

COMMON=(--prefix="$PREFIX" --with-debug "${EXTRA[@]}")

stop_nginx() {
    if [ -f "$PREFIX/logs/nginx.pid" ] && [ -x "$NGINX" ]; then
        "$NGINX" -s stop 2>/dev/null || true
        sleep 1
    fi
}

show() {
    echo "\$ curl -s -i http://127.0.0.1:8080$1"
    curl -s -i "http://127.0.0.1:8080$1" || true
    echo
}

prepare_files() {
    mkdir -p "$PREFIX/html/backend"
    cat > "$PREFIX/html/index.html" <<'EOF'
<h1>nginx-learn static page</h1>
EOF
    cat > "$PREFIX/html/backend/index.html" <<'EOF'
backend says hi (served by the 127.0.0.1:9090 server)
EOF
    # nginx.conf: hello_learning lines stay commented
    cp learning/conf/nginx-learn.conf "$PREFIX/conf/nginx.conf"
    # nginx-hello.conf: hello_learning lines enabled
    sed 's/#HELLO //' learning/conf/nginx-learn.conf > "$PREFIX/conf/nginx-hello.conf"
}

# ---------------------------------------------------------------- BEFORE

step "1/6 build STOCK nginx (no sample module)"
stop_nginx
auto/configure "${COMMON[@]}" > /tmp/nginx-configure-stock.log
make -j"$JOBS" > /tmp/nginx-make-stock.log
make install > /dev/null
"$NGINX" -V 2>&1 | tail -1

step "2/6 start stock nginx and observe"
prepare_files
"$NGINX" -t
"$NGINX"
sleep 1
ps -o pid,ppid,cmd -C nginx || true
show /
show /api/
show /hello

step "3/6 stock nginx does not know the hello_learning directive"
"$NGINX" -t -c "$PREFIX/conf/nginx-hello.conf" || echo "(expected failure above)"

# ---------------------------------------------------------------- AFTER

step "4/6 rebuild WITH --add-module=learning/modules/hello_learning"
stop_nginx
auto/configure "${COMMON[@]}" --add-module=learning/modules/hello_learning \
    > /tmp/nginx-configure-hello.log
make -j"$JOBS" > /tmp/nginx-make-hello.log
make install > /dev/null
"$NGINX" -V 2>&1 | tail -1

step "5/6 start new nginx with the hello config"
"$NGINX" -t -c "$PREFIX/conf/nginx-hello.conf"
"$NGINX" -c "$PREFIX/conf/nginx-hello.conf"
sleep 1
show /hello
show /hello
show /

step "6/6 logs"
tail -n 5 "$PREFIX/logs/access.log"

echo
echo "nginx is still running. Stop it with:  $NGINX -s stop"
