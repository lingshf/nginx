# nginx 学习指南（lingshf/nginx fork · `learning` 分支）

> 目标：看完这份文档并跟着做一遍，你能说清楚 nginx 是什么、怎么用、源码怎么读、怎么改，
> 并且亲手编译出一个**带自定义模块的 nginx**，用 `curl` 看到修改前后的区别。
>
> 环境：Windows + WSL Ubuntu 24.04。命令、文件名、函数名保持英文。
> 对应源码版本：nginx 1.31.11（`src/core/nginx.h`）。

目录

1. [nginx 是什么：核心概念](#1-nginx-是什么核心概念)
2. [快速上手：在 WSL 里编译并运行（无需 root）](#2-快速上手在-wsl-里编译并运行无需-root)
3. [怎么用：配置、静态站点、反向代理、reload、日志](#3-怎么用配置静态站点反向代理reload日志)
4. [样例功能：hello_learning 模块（改代码 → 编译 → 对比）](#4-样例功能hello_learning-模块改代码--编译--对比)
5. [源码怎么读：架构与代码地图](#5-源码怎么读架构与代码地图)
6. [怎么改：常见修改方式](#6-怎么改常见修改方式)
7. [怎么调试](#7-怎么调试)
8. [验证记录 / 待用户验证](#8-验证记录--待用户验证)

本目录文件：

| 路径 | 作用 |
|---|---|
| `learning/README.md` | 本文档 |
| `learning/demo.sh` | 一键演示：编译原版 → 观察 → 编译带模块版本 → 观察差异 |
| `learning/conf/nginx-learn.conf` | 学习用配置（8080 端口、静态站点、反向代理、自定义 header、hello 模块） |
| `learning/modules/hello_learning/config` | 模块的构建描述文件（被 `auto/configure --add-module` 读取） |
| `learning/modules/hello_learning/ngx_http_hello_learning_module.c` | 样例模块源码（约 190 行，带注释） |

---

## 1. nginx 是什么：核心概念

nginx 是一个高性能的 **Web 服务器 / 反向代理 / 负载均衡器**（也能做 TCP/UDP 代理 `stream`、邮件代理 `mail`）。
它最常见的用法：

- 直接提供静态文件（HTML、图片、JS）。
- 放在应用服务（Java/Python/Node…）前面做**反向代理**：接收客户端请求，转发给后端（upstream），再把结果返回。
- 做 TLS 终结、负载均衡、缓存、限流、访问控制。

### 1.1 master / worker 进程模型

```
            ┌──────────────────────────┐
  信号 ───▶ │ master process (root/你) │  读配置、打开端口、管理 worker
            └──────────┬───────────────┘
          fork()       │
      ┌────────────────┼────────────────┐
      ▼                ▼                ▼
 worker process   worker process   worker process   每个 worker 单线程，
 (event loop)     (event loop)     (event loop)     各自处理成千上万个连接
```

- **master**：解析配置、监听端口、fork 出 worker、处理信号（`reload` / `stop` / `reopen`）。它**不处理请求**。
- **worker**：真正处理连接。数量由 `worker_processes` 决定（一般 = CPU 核数）。
- 各 worker 之间内存**不共享**（除非显式用共享内存 `ngx_shm_zone`）。样例模块里的“每个 worker 的请求计数器”就是为了让你亲眼看到这一点。
- `reload`（`nginx -s reload`）：master 重新读配置，启动新 worker，让旧 worker 处理完手头请求后退出 —— **不中断服务**。

### 1.2 事件循环 / epoll

worker 是**单线程 + 非阻塞 I/O + 事件驱动**：

```
for ( ;; ) {
    ngx_process_events_and_timers(cycle);   // 等 epoll_wait 返回 → 调用每个就绪事件的 handler
}
```

在 Linux 上默认使用 `epoll`（`src/event/modules/ngx_epoll_module.c`）。一个连接的读/写准备好了，就调用它挂的回调函数（`ev->handler`）。
所以 nginx 的代码大量是“**回调 + 状态机**”风格：读不完就返回 `NGX_AGAIN`，等下次事件再继续。

### 1.3 模块（module）

nginx 几乎所有功能都是模块：`ngx_http_static_module`（静态文件）、`ngx_http_proxy_module`（反向代理）、`ngx_http_gzip_filter_module`……

- 每个模块是一个 `ngx_module_t` 结构体，声明自己支持哪些**指令**（`ngx_command_t[]`）以及各种回调。
- 模块是**编译期**选择的：`auto/configure --with-xxx / --without-xxx / --add-module=路径`。（也可以 `--add-dynamic-module` 编成 `.so`。）
- 编译后可以用 `nginx -V` 看到 configure 参数。

### 1.4 配置上下文（context）

```nginx
# main 上下文
worker_processes 2;
events { ... }                 # events 上下文
http {                         # http 上下文
    server {                   # server 上下文（一个虚拟主机）
        listen 8080;
        location /api/ {       # location 上下文（按 URI 匹配）
            proxy_pass http://127.0.0.1:9090/;
        }
    }
}
```

指令只能写在它允许的上下文里（模块里用 `NGX_HTTP_LOC_CONF` 等标志声明）。
外层的设置会被内层**继承/合并**（模块里的 `merge_loc_conf` 回调负责）。

### 1.5 HTTP 请求处理阶段（phases）

一个 HTTP 请求在 worker 里会依次经过这些阶段（`src/http/ngx_http_core_module.h`）：

```
POST_READ → SERVER_REWRITE → FIND_CONFIG(选 location) → REWRITE → POST_REWRITE
→ PREACCESS(限流) → ACCESS(allow/deny, auth) → POST_ACCESS → PRECONTENT(try_files)
→ CONTENT(生成响应: static / proxy / 你的模块) → LOG(写 access.log)
```

响应生成后再经过 **output filter 链**：header filter（加/改响应头）→ body filter（gzip、chunked…）→ `ngx_http_write_filter` 写到 socket。

### 1.6 upstream / proxy

`proxy_pass` 把请求转发给后端。核心机制在 `src/http/ngx_http_upstream.c`（通用的“连接后端、发请求、收响应、转发给客户端”框架），
`ngx_http_proxy_module.c`、`ngx_http_fastcgi_module.c` 等是它的具体协议实现。`upstream {}` 块可以定义多台后端做负载均衡。

---

## 2. 快速上手：在 WSL 里编译并运行（无需 root）

> ⚠️ 一定要在 **WSL 的 Linux 家目录**（`~`，即 `/home/<你>`）里 clone 和编译，**不要放在 `/mnt/c/...`**：
> `/mnt/c` 是 Windows 文件系统，速度慢、权限和换行符（CRLF）都会出问题。

### 2.1 安装依赖（需要一次 sudo 密码）

```bash
sudo apt update
sudo apt install -y build-essential git curl libpcre2-dev zlib1g-dev libssl-dev gdb
```

| 包 | 用途 | 缺了会怎样 |
|---|---|---|
| `build-essential` | gcc、make | 无法编译 |
| `libpcre2-dev` | 正则（`rewrite`、`return`、`location ~ 正则`） | 需加 `--without-http_rewrite_module`，`return`/`rewrite` 不可用 |
| `zlib1g-dev` | gzip 压缩 | 需加 `--without-http_gzip_module` |
| `libssl-dev` | HTTPS（`--with-http_ssl_module`） | 不能开 HTTPS |
| `gdb` | 调试 | 不能单步调试 |

### 2.2 获取源码

```bash
cd ~
git clone -b learning https://github.com/lingshf/nginx.git nginx
cd nginx
git log --oneline -3          # 能看到 learning 相关提交
```

想跟上游同步时：`git remote add upstream https://github.com/nginx/nginx.git && git fetch upstream`。

### 2.3 配置、编译、安装到自己的目录

```bash
cd ~/nginx
auto/configure \
    --prefix=$HOME/nginx-learn \
    --with-debug \
    --with-http_ssl_module          # 没装 libssl-dev 就去掉这一行
#   --without-http_rewrite_module   # 没装 libpcre2-dev 时加上这一行

make -j$(nproc)                     # 产物在 objs/nginx
make install                        # 安装到 ~/nginx-learn/{sbin,conf,html,logs}
```

- `--prefix` 指定安装目录。放在家目录下，就**完全不需要 root**。
- `--with-debug` 打开调试日志能力（见第 7 节）。
- `auto/configure` 会生成 `objs/Makefile`、`objs/ngx_auto_config.h`、`objs/ngx_modules.c`（**编译进来的模块列表**，值得打开看看）。

### 2.4 运行与验证

学习配置里用的是 **8080** 端口（1024 以下的端口需要 root，所以不用 80）。

```bash
cp learning/conf/nginx-learn.conf ~/nginx-learn/conf/nginx.conf
mkdir -p ~/nginx-learn/html/backend
echo '<h1>nginx-learn static page</h1>' > ~/nginx-learn/html/index.html
echo 'backend says hi' > ~/nginx-learn/html/backend/index.html

~/nginx-learn/sbin/nginx -t        # 检查配置语法
~/nginx-learn/sbin/nginx           # 启动（后台运行）
ps -o pid,ppid,cmd -C nginx        # 看到 1 个 master + 2 个 worker
curl -i http://127.0.0.1:8080/
~/nginx-learn/sbin/nginx -s stop   # 停止
```

期望看到（节选）：

```
    PID    PPID CMD
  56276   52837 nginx: master process /home/<你>/nginx-learn/sbin/nginx
  56277   56276 nginx: worker process
  56278   56276 nginx: worker process

HTTP/1.1 200 OK
Server: nginx/1.31.11
Content-Type: text/html
X-Learning: nginx-learn
...
<h1>nginx-learn static page</h1>
```

> Windows 浏览器也可以直接打开 `http://localhost:8080/`（WSL2 会自动转发 localhost）。

### 2.5 一键演示

上面的所有步骤 + 第 4 节的前后对比，都写在 `learning/demo.sh` 里：

```bash
cd ~/nginx
bash learning/demo.sh
```

---

## 3. 怎么用：配置、静态站点、反向代理、reload、日志

完整配置见 `learning/conf/nginx-learn.conf`，下面逐段解释。

### 3.1 常用命令

| 命令 | 作用 |
|---|---|
| `nginx -t` | 测试配置是否正确（改配置后**先跑这个**） |
| `nginx` | 启动 |
| `nginx -s reload` | 平滑重载配置（不断连接） |
| `nginx -s stop` / `quit` | 立即停止 / 处理完请求后优雅停止 |
| `nginx -s reopen` | 重新打开日志文件（日志轮转用） |
| `nginx -V` | 显示版本和 configure 参数 |
| `nginx -c 文件` | 指定配置文件 |
| `nginx -p 目录` | 指定 prefix（覆盖编译时的 `--prefix`） |

（上面的 `nginx` 都指 `~/nginx-learn/sbin/nginx`，可以 `export PATH=$HOME/nginx-learn/sbin:$PATH`。）

`-s reload` 本质是给 master 发 `SIGHUP`：`kill -HUP $(cat ~/nginx-learn/logs/nginx.pid)`。

### 3.2 静态站点 + 自定义响应头

```nginx
server {
    listen       8080;
    location / {
        root        html;                              # 相对 prefix → ~/nginx-learn/html
        index       index.html;
        add_header  X-Learning  "nginx-learn" always;  # 给响应加一个头
    }
}
```

`curl -i http://127.0.0.1:8080/` 能看到 `X-Learning: nginx-learn`。
这是**只改配置、不改代码**就能得到的变化。

### 3.3 反向代理

```nginx
server {                           # 一个假的“后端”，监听 9090
    listen  127.0.0.1:9090;
    root    html/backend;
}
server {
    listen 8080;
    location /api/ {
        proxy_pass        http://127.0.0.1:9090/;   # /api/x → 后端的 /x
        proxy_set_header  X-Real-IP  $remote_addr;
    }
}
```

`curl -i http://127.0.0.1:8080/api/` → 返回 `backend says hi ...`。
注意 `proxy_pass` 末尾有没有 `/` 的区别：有 `/` 时会把匹配到的 `/api/` 前缀替换掉。

### 3.4 reload 实验

```bash
ps -o pid,ppid,cmd -C nginx                 # 记下 worker 的 PID
sed -i 's/"nginx-learn"/"reloaded"/' ~/nginx-learn/conf/nginx.conf
~/nginx-learn/sbin/nginx -t && ~/nginx-learn/sbin/nginx -s reload
ps -o pid,ppid,cmd -C nginx                 # master PID 不变，worker PID 都换了
curl -sI http://127.0.0.1:8080/ | grep X-Learning   # X-Learning: reloaded
```

### 3.5 日志

| 文件 | 内容 |
|---|---|
| `~/nginx-learn/logs/access.log` | 每个请求一行（格式由 `log_format learn` 定义） |
| `~/nginx-learn/logs/error.log` | 启动信息、错误；级别由 `error_log ... info;` 控制 |
| `~/nginx-learn/logs/nginx.pid` | master 的 PID |

```bash
tail -f ~/nginx-learn/logs/access.log
# 127.0.0.1 [04/Dec/2026:18:27:45 -0800] "GET /api/ HTTP/1.1" 200 54 rt=0.001
```

---

## 4. 样例功能：hello_learning 模块（改代码 → 编译 → 对比）

### 4.1 功能

新增一个 location 级指令：

```nginx
location = /hello {
    hello_learning "Hello from hello_learning, client=$remote_addr";
}
```

访问 `/hello` 时：

- 返回 `text/plain`，内容是指令参数（**支持 nginx 变量**，比如 `$remote_addr`）；
- 再追加一行：处理这个请求的 **worker PID** 和**该 worker 已处理的 hello 请求数**；
- 响应头里多一个 `X-Hello-Learning: 1`。

它覆盖了写 nginx 模块最核心的几个点：定义指令、location 配置的创建/合并、在 CONTENT 阶段注册 handler、读取变量、从内存池分配、加响应头、发送响应、debug 日志。

### 4.2 代码导读（`learning/modules/hello_learning/`）

**`config`**：告诉 `auto/configure` 这是一个 HTTP 模块、源码文件是哪个。`--add-module=learning/modules/hello_learning` 时会被 source 进来。

**`ngx_http_hello_learning_module.c`** 从上往下读：

| 代码 | 作用 |
|---|---|
| `ngx_http_hello_learning_loc_conf_t` | 本模块在每个 location 的配置：一个“复杂值” `text`（可含变量） |
| `ngx_http_hello_learning_commands[]` | 声明指令 `hello_learning`：只能写在 location（`NGX_HTTP_LOC_CONF`），带 1 个参数（`NGX_CONF_TAKE1`） |
| `ngx_http_hello_learning_module_ctx` | HTTP 模块回调：只用到 `create_loc_conf` / `merge_loc_conf` |
| `ngx_http_hello_learning_module` | 模块本体 `ngx_module_t`，`NGX_HTTP_MODULE` 类型 |
| `ngx_http_hello_learning()` | **解析配置时**被调用：用 `ngx_http_set_complex_value_slot` 编译参数；然后把 `clcf->handler` 设为我们的 handler —— 这就是“这个 location 的内容由我来生成” |
| `ngx_http_hello_learning_handler()` | **处理请求时**（CONTENT 阶段）被调用：<br>① 只允许 GET/HEAD<br>② `ngx_http_discard_request_body` 丢弃请求体<br>③ `ngx_http_complex_value` 展开变量<br>④ 计数器 +1，`ngx_log_debug2` 写调试日志<br>⑤ `ngx_pnalloc(r->pool, …)` 从**请求内存池**分配（请求结束自动释放，不用 free）<br>⑥ `ngx_list_push(&r->headers_out.headers)` 加响应头<br>⑦ `ngx_http_send_response` 发送头和体 |

调用链（handler 是怎么被调到的）：

```
ngx_http_core_content_phase()           src/http/ngx_http_core_module.c
  └─ r->content_handler(r)              FIND_CONFIG 阶段从 clcf->handler 拷过来
       └─ ngx_http_hello_learning_handler(r)
            └─ ngx_http_send_response() → ngx_http_send_header() → header filters
                                         → ngx_http_output_filter() → body filters → write
```

### 4.3 前后对比（实际在 WSL 中跑出的结果）

**BEFORE —— 原版 nginx（没有模块）**

```bash
cd ~/nginx
auto/configure --prefix=$HOME/nginx-learn --with-debug   # (+ --without-http_rewrite_module 如无 PCRE)
make -j$(nproc) && make install
sed 's/#HELLO //' learning/conf/nginx-learn.conf > ~/nginx-learn/conf/nginx-hello.conf

~/nginx-learn/sbin/nginx -t -c ~/nginx-learn/conf/nginx-hello.conf
```

```
nginx: [emerg] unknown directive "hello_learning" in /home/<你>/nginx-learn/conf/nginx-hello.conf:50
nginx: configuration file /home/<你>/nginx-learn/conf/nginx-hello.conf test failed
```

用不含 hello 的配置启动后：

```
$ curl -s -i http://127.0.0.1:8080/hello
HTTP/1.1 404 Not Found
Server: nginx/1.31.11
...
```

**AFTER —— 加上模块重新编译**

```bash
~/nginx-learn/sbin/nginx -s stop
auto/configure --prefix=$HOME/nginx-learn --with-debug \
    --add-module=learning/modules/hello_learning
make -j$(nproc) && make install
~/nginx-learn/sbin/nginx -V 2>&1 | tail -1     # 能看到 --add-module=...
~/nginx-learn/sbin/nginx -c ~/nginx-learn/conf/nginx-hello.conf
curl -s -i http://127.0.0.1:8080/hello
curl -s -i http://127.0.0.1:8080/hello
```

```
HTTP/1.1 200 OK
Server: nginx/1.31.11
Content-Type: text/plain
Content-Length: 90
Connection: keep-alive
X-Hello-Learning: 1

Hello from hello_learning, client=127.0.0.1
worker pid: 59760, requests in this worker: 1

HTTP/1.1 200 OK
...
X-Hello-Learning: 1

Hello from hello_learning, client=127.0.0.1
worker pid: 59761, requests in this worker: 1
```

观察点：

- `nginx -t` 从 `unknown directive` 变成 `test is successful`；`/hello` 从 404 变成 200。
- 多了 `X-Hello-Learning: 1` 响应头，`Content-Type` 是 `text/plain`。
- 两次请求的 **worker pid 不同**、计数各自从 1 开始 → 证明请求被分到不同 worker，且 worker 之间内存不共享。
  （多请求几次就会看到计数增长；把 `worker_processes` 改成 1 再 reload，计数会连续增长。）

### 4.4 看代码差异

```bash
git diff --stat origin/master..learning   # learning 分支新增了哪些文件
git show learning -- learning/modules   # 模块源码
cat objs/ngx_modules.c | grep hello     # configure 把模块注册进了模块列表
```

样例模块**没有修改 nginx 原有的任何源文件**（`src/` 未改动），完全通过 `--add-module` 接入 —— 这也是给 nginx 加功能的推荐方式。

### 4.5 动手练习

1. 把计数器改为同时输出 `$request_uri`：配置里写 `hello_learning "uri=$request_uri";`，不需要改 C 代码，reload 即可。
2. 改 C 代码：把响应头 `X-Hello-Learning` 的值改成当前计数（提示：`ngx_pnalloc` + `ngx_sprintf` 生成字符串），`make && make install`，**stop 再启动**（换了二进制，reload 不会加载新代码）。
3. 改核心代码（体会改 `src/`）：编辑 `src/core/nginx.h`，把 `#define NGINX_VER "nginx/" NGINX_VERSION` 改为 `"nginx-learn/" NGINX_VERSION`，重新编译安装后 `curl -I` 会看到 `Server: nginx-learn/1.31.11`。实验完 `git checkout src/core/nginx.h` 还原。
4. 编成动态模块：`--add-dynamic-module=learning/modules/hello_learning`，安装后在配置 main 上下文加 `load_module modules/ngx_http_hello_learning_module.so;`。

---

## 5. 源码怎么读：架构与代码地图

### 5.1 目录结构

| 目录 | 内容 |
|---|---|
| `auto/` | 构建系统（shell 脚本）：`auto/configure` 入口、`auto/modules` 决定编译哪些模块、`auto/options` 列出所有 `--with/--without` |
| `conf/` | 默认配置 `nginx.conf`、`mime.types` |
| `src/core/` | 核心：`nginx.c`(main)、`ngx_cycle.c`(配置周期)、`ngx_conf_file.c`(配置解析)、内存池 `ngx_palloc.c`、字符串、数组/链表/红黑树等数据结构 |
| `src/event/` | 事件框架：`ngx_event.c`、`ngx_event_accept.c`、定时器、`modules/ngx_epoll_module.c` |
| `src/os/unix/` | 平台相关：进程模型 `ngx_process_cycle.c`、信号、socket、文件 I/O |
| `src/http/` | HTTP 框架：`ngx_http.c`(解析 http{} 块)、`ngx_http_request.c`(连接→请求)、`ngx_http_core_module.c`(阶段引擎)、`ngx_http_upstream.c`(后端框架)、`ngx_http_parse.c`(协议解析) |
| `src/http/modules/` | 各 HTTP 功能模块：static、index、proxy、gzip、rewrite、access、limit_req… |
| `src/http/v2/`, `v3/` | HTTP/2、HTTP/3(QUIC) |
| `src/stream/`, `src/mail/` | TCP/UDP 代理、邮件代理 |
| `objs/` | configure/编译产物（不在 git 里） |

### 5.2 推荐阅读顺序与入口函数

行号对应 1.31.11，版本变化时用 `grep -n '^函数名(' -r src` 搜索。

**① 启动：配置解析与进程创建**

| 函数 | 位置 | 看什么 |
|---|---|---|
| `main` | `src/core/nginx.c:200` | 解析命令行（`-t`、`-s`）、`ngx_init_cycle`、决定走 master 模式还是单进程 |
| `ngx_init_cycle` | `src/core/ngx_cycle.c:39` | 创建 cycle、调用各模块 `create_conf`、`ngx_conf_parse` 解析配置、打开监听 socket |
| `ngx_conf_parse` | `src/core/ngx_conf_file.c:161` | 逐个读取指令 → 找到对应 `ngx_command_t` → 调用其 `set` 回调（样例中就是 `ngx_http_hello_learning`） |
| `ngx_http_block` | `src/http/ngx_http.c:123` | 解析 `http {}`：创建/合并 main/srv/loc 配置，`ngx_http_init_phase_handlers`(:455) 构建阶段处理器数组 |

**② 进程模型**

| 函数 | 位置 | 看什么 |
|---|---|---|
| `ngx_master_process_cycle` | `src/os/unix/ngx_process_cycle.c:74` | master 主循环：`sigsuspend` 等信号，处理 reload/stop |
| `ngx_start_worker_processes` | 同文件 `:358` | fork 出 worker |
| `ngx_worker_process_cycle` | 同文件 `:729` | worker 主循环：`for (;;) ngx_process_events_and_timers(cycle);` |
| `ngx_single_process_cycle` | 同文件 `:301` | `master_process off;` 时的单进程模式（调试方便） |
| `ngx_signal_handler` | `src/os/unix/ngx_process.c:319` | 信号 → 设置 `ngx_reconfigure` 等全局标志 |

**③ 事件循环**

| 函数 | 位置 | 看什么 |
|---|---|---|
| `ngx_process_events_and_timers` | `src/event/ngx_event.c:195` | 计算超时 → 调 `ngx_process_events`（即 epoll）→ 处理定时器和延迟事件 |
| `ngx_epoll_process_events` | `src/event/modules/ngx_epoll_module.c:784` | `epoll_wait`，对每个就绪事件调用 `rev->handler` / `wev->handler` |
| `ngx_event_accept` | `src/event/ngx_event_accept.c:21` | 监听 socket 可读 → `accept` → 调用 `ls->handler`（HTTP 时是 `ngx_http_init_connection`） |

**④ HTTP 请求：从连接到 phase**

| 函数 | 位置 | 看什么 |
|---|---|---|
| `ngx_http_init_connection` | `src/http/ngx_http_request.c:211` | 新连接，读事件 handler 设为 `ngx_http_wait_request_handler` |
| `ngx_http_wait_request_handler` | 同文件 `:377` | 有数据可读，创建 `ngx_http_request_t` |
| `ngx_http_process_request_line` | 同文件 `:1115` | 解析请求行（方法、URI、版本） |
| `ngx_http_process_request_headers` | 同文件 `:1401` | 解析请求头 |
| `ngx_http_process_request` | 同文件 `:2126` | 头读完了，开始处理 → `ngx_http_handler` |
| `ngx_http_handler` | `src/http/ngx_http_core_module.c:848` | 设置 phase 起点 |
| `ngx_http_core_run_phases` | 同文件 `:894` | **阶段引擎**：依次调用每个 phase handler 的 `checker` |
| `ngx_http_core_content_phase` | 同文件 `:1302` | CONTENT 阶段：调用 `r->content_handler`（hello / proxy）或 static/index 等 |
| `ngx_http_static_handler` | `src/http/modules/ngx_http_static_module.c:49` | 最简单的内容模块范例：打开文件、发头、发文件 |
| `ngx_http_finalize_request` | `src/http/ngx_http_request.c:2743` | 请求结束：写日志、keepalive 或关闭连接 |

**⑤ 输出：filter 链**

| 函数 | 位置 | 看什么 |
|---|---|---|
| `ngx_http_send_header` | `src/http/ngx_http_core_module.c:1904` | 进入 header filter 链（`ngx_http_top_header_filter`） |
| `ngx_http_output_filter` | 同文件 `:1957` | 进入 body filter 链（`ngx_http_top_body_filter`） |
| `ngx_http_header_filter` | `src/http/ngx_http_header_filter_module.c:161` | 把 `headers_out` 序列化成 `HTTP/1.1 200 OK...` 文本 |
| `ngx_http_write_filter` | `src/http/ngx_http_write_filter_module.c:48` | 链的最末端，真正 `writev`/`sendfile` |

filter 的顺序由编译进来的模块顺序决定，看 `objs/ngx_modules.c` 中 `ngx_modules[]` 的 filter 部分（**越靠后的越先执行**）。

**⑥ 反向代理**

| 函数 | 位置 | 看什么 |
|---|---|---|
| `ngx_http_proxy_handler` | `src/http/modules/ngx_http_proxy_module.c:876` | proxy 的 content handler：设置 upstream 回调（create_request、process_header…） |
| `ngx_http_upstream_init` | `src/http/ngx_http_upstream.c:549` | 通用后端框架：选后端、非阻塞 connect、发请求、读响应、转发 |

### 5.3 必须认识的几个数据结构

| 类型 | 定义 | 一句话 |
|---|---|---|
| `ngx_cycle_t` | `src/core/ngx_cycle.h` | 一次配置加载的全部状态（监听、连接池、模块配置）；reload 会建新的 cycle |
| `ngx_module_t` / `ngx_command_t` | `src/core/ngx_module.h`, `ngx_conf_file.h` | 模块 / 指令描述 |
| `ngx_connection_t` + `ngx_event_t` | `src/core/ngx_connection.h`, `src/event/ngx_event.h` | 一个 socket 及其读/写事件（`handler` 回调） |
| `ngx_http_request_t` | `src/http/ngx_http_request.h` | 一个 HTTP 请求：`headers_in`、`headers_out`、`pool`、`uri`、`args`… |
| `ngx_pool_t` | `src/core/ngx_palloc.h` | 内存池：随请求/连接/cycle 一起释放 |
| `ngx_str_t` | `src/core/ngx_string.h` | `{len, data}`，**不保证以 `\0` 结尾** |
| `ngx_buf_t` / `ngx_chain_t` | `src/core/ngx_buf.h` | 输出数据块和链表，filter 之间传递的就是它 |

返回码约定：`NGX_OK`、`NGX_ERROR`、`NGX_AGAIN`（还没完，等下次事件）、`NGX_DECLINED`（我不处理，交给下一个）、`NGX_DONE`。

---

## 6. 怎么改：常见修改方式

| 想做的事 | 推荐方式 |
|---|---|
| 改行为但不改代码 | 改配置（指令文档：<https://nginx.org/en/docs/>），`nginx -t && nginx -s reload` |
| 新增指令 / 新的内容生成 | 写一个 **content handler 模块**（参照 `hello_learning`、`ngx_http_empty_gif_module.c`） |
| 修改所有响应的头或体 | 写一个 **filter 模块**（参照 `ngx_http_headers_filter_module.c`(`add_header`)、`ngx_http_sub_filter_module.c`） |
| 在 access 阶段做鉴权 | 在 `postconfiguration` 里往 `cmcf->phases[NGX_HTTP_ACCESS_PHASE].handlers` 注册（参照 `ngx_http_access_module.c`） |
| 新增变量 `$xxx` | `ngx_http_add_variable`（参照 `ngx_http_realip_module.c`） |
| 改核心行为 | 直接改 `src/`（如第 4.5 节练习 3），但升级上游时容易冲突 |

改代码后的循环：

```bash
make -j$(nproc)                  # 只改 .c 时无需重新 configure
make install
~/nginx-learn/sbin/nginx -s stop; ~/nginx-learn/sbin/nginx   # 新二进制要重启
# 新增/删除模块、改 configure 参数 → 需要重新 auto/configure
```

> 代码风格：nginx 有严格的风格（4 空格缩进、80 列、变量声明按类型长度对齐、函数名单独一行），
> 见 <https://nginx.org/en/docs/dev/development_guide.html#code_style>。官方开发指南也是读源码的最佳参考。

---

## 7. 怎么调试

### 7.1 debug 日志（需要 `--with-debug` 编译）

```nginx
error_log  logs/debug.log  debug;        # main 上下文
# 只对某个客户端开 debug：events { debug_connection 127.0.0.1; }
```

```bash
~/nginx-learn/sbin/nginx -s reload
curl -s http://127.0.0.1:8080/hello > /dev/null
grep -E 'generic phase|content phase|hello_learning:' ~/nginx-learn/logs/debug.log | head
```

可以看到每个阶段的执行（数字是 phase handler 的序号），以及样例模块打的那行（实测输出）：

```
2026/12/04 18:31:54 [debug] 60950#0: *4 generic phase: 1
2026/12/04 18:31:54 [debug] 60950#0: *4 generic phase: 2
2026/12/04 18:31:54 [debug] 60950#0: *4 generic phase: 6
2026/12/04 18:31:54 [debug] 60950#0: *4 content phase: 8
2026/12/04 18:31:54 [debug] 60951#0: *5 hello_learning: "Hello from hello_learning, client=127.0.0.1", request #1 in this worker
```

`60950#0` 是 worker PID，`*4` 是连接序号 —— 排查问题时按 `*N` 过滤一个连接的全部日志。

用 `nginx -V` 确认二进制带有 `--with-debug`。

### 7.2 单进程 + 前台运行（gdb 友好）

在配置 main 上下文加：

```nginx
daemon          off;    # 不转入后台
master_process  off;    # 不 fork worker，就一个进程处理一切（仅用于调试！）
```

### 7.3 gdb

编译时去掉优化以便单步：

```bash
auto/configure --prefix=$HOME/nginx-learn --with-debug \
    --add-module=learning/modules/hello_learning \
    --with-cc-opt='-O0 -g'
make -j$(nproc) && make install

gdb --args ~/nginx-learn/sbin/nginx -c ~/nginx-learn/conf/nginx-hello.conf \
    -g 'daemon off; master_process off;'
(gdb) break ngx_http_hello_learning_handler
(gdb) run
# 另开一个终端：curl http://127.0.0.1:8080/hello
(gdb) bt          # 看完整调用栈：epoll → ... → content phase → 你的 handler
(gdb) p *r->headers_in.host
(gdb) p r->uri
(gdb) next / step / continue
```

也可以 attach 到正在运行的 worker：`sudo gdb -p <worker pid>`。

### 7.4 其他

- `strace -f -p <worker pid>`：看系统调用（`epoll_wait`、`accept4`、`recvfrom`、`writev`）。
- 配置错误先看 `nginx -t` 和 `logs/error.log`。
- 端口被占用：`ss -ltnp | grep 8080`。

---

## 8. 验证记录 / 待用户验证

在 WSL Ubuntu 24.04（gcc 13，nginx 1.31.11）上**实际执行并通过**：

- ✅ `bash learning/demo.sh` 全流程（原版编译 → 运行 → `/hello` 404 + `unknown directive` → 加模块重新编译 → `/hello` 200 + `X-Hello-Learning` + 不同 worker pid）。第 4.3 节的输出就是这次运行的真实结果。
- ✅ 静态站点、`add_header`、反向代理 `/api/`、access.log。
- ✅ 第 3.4 节 reload（master PID 不变、worker PID 更换）；第 7.1 节 debug 日志。
- ✅ 第 4.5 节练习 3（`Server: nginx-learn/1.31.11`）和练习 4（动态模块 `.so` + `load_module`）。
- ✅ 由于当时机器上**未安装 `libpcre2-dev` / `libssl-dev` / `gdb`**，上述验证使用了 `--without-http_rewrite_module`、未开 SSL（`demo.sh` 会自动检测 PCRE 并加这个参数）。

**待用户验证**（需要先执行第 2.1 节的 `sudo apt install`）：

- ⏳ 带 PCRE 的完整编译（不加 `--without-http_rewrite_module`），以及 `--with-http_ssl_module`。
- ⏳ 第 7.3 节 gdb 调试步骤。
