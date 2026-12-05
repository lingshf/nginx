
/*
 * Learning sample: a minimal content-handler module.
 *
 *     location = /hello {
 *         hello_learning "Hello, $remote_addr";
 *     }
 *
 * The response body is the (variable-expanded) text, followed by the pid
 * of the worker that served it and a per-worker request counter.  The
 * response also carries an "X-Hello-Learning: 1" header.
 */


#include <ngx_config.h>
#include <ngx_core.h>
#include <ngx_http.h>


typedef struct {
    ngx_http_complex_value_t  *text;
} ngx_http_hello_learning_loc_conf_t;


static ngx_int_t ngx_http_hello_learning_handler(ngx_http_request_t *r);
static void *ngx_http_hello_learning_create_loc_conf(ngx_conf_t *cf);
static char *ngx_http_hello_learning_merge_loc_conf(ngx_conf_t *cf,
    void *parent, void *child);
static char *ngx_http_hello_learning(ngx_conf_t *cf, ngx_command_t *cmd,
    void *conf);


static ngx_command_t  ngx_http_hello_learning_commands[] = {

    { ngx_string("hello_learning"),
      NGX_HTTP_LOC_CONF|NGX_CONF_TAKE1,
      ngx_http_hello_learning,
      NGX_HTTP_LOC_CONF_OFFSET,
      offsetof(ngx_http_hello_learning_loc_conf_t, text),
      NULL },

      ngx_null_command
};


static ngx_http_module_t  ngx_http_hello_learning_module_ctx = {
    NULL,                                  /* preconfiguration */
    NULL,                                  /* postconfiguration */

    NULL,                                  /* create main configuration */
    NULL,                                  /* init main configuration */

    NULL,                                  /* create server configuration */
    NULL,                                  /* merge server configuration */

    ngx_http_hello_learning_create_loc_conf, /* create location conf */
    ngx_http_hello_learning_merge_loc_conf   /* merge location conf */
};


ngx_module_t  ngx_http_hello_learning_module = {
    NGX_MODULE_V1,
    &ngx_http_hello_learning_module_ctx,   /* module context */
    ngx_http_hello_learning_commands,      /* module directives */
    NGX_HTTP_MODULE,                       /* module type */
    NULL,                                  /* init master */
    NULL,                                  /* init module */
    NULL,                                  /* init process */
    NULL,                                  /* init thread */
    NULL,                                  /* exit thread */
    NULL,                                  /* exit process */
    NULL,                                  /* exit master */
    NGX_MODULE_V1_PADDING
};


/* each worker process has its own copy of this counter */
static ngx_uint_t  ngx_http_hello_learning_requests;

static ngx_str_t  ngx_http_hello_learning_type = ngx_string("text/plain");


static ngx_int_t
ngx_http_hello_learning_handler(ngx_http_request_t *r)
{
    u_char                              *p;
    size_t                               len;
    ngx_int_t                            rc;
    ngx_str_t                            text;
    ngx_table_elt_t                     *h;
    ngx_http_complex_value_t             cv;
    ngx_http_hello_learning_loc_conf_t  *hlcf;

    if (!(r->method & (NGX_HTTP_GET|NGX_HTTP_HEAD))) {
        return NGX_HTTP_NOT_ALLOWED;
    }

    rc = ngx_http_discard_request_body(r);

    if (rc != NGX_OK) {
        return rc;
    }

    hlcf = ngx_http_get_module_loc_conf(r, ngx_http_hello_learning_module);

    if (ngx_http_complex_value(r, hlcf->text, &text) != NGX_OK) {
        return NGX_HTTP_INTERNAL_SERVER_ERROR;
    }

    ngx_http_hello_learning_requests++;

    ngx_log_debug2(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                   "hello_learning: \"%V\", request #%ui in this worker",
                   &text, ngx_http_hello_learning_requests);

    len = text.len + sizeof("\nworker pid: , requests in this worker: \n") - 1
          + NGX_INT64_LEN + NGX_INT_T_LEN;

    p = ngx_pnalloc(r->pool, len);
    if (p == NULL) {
        return NGX_HTTP_INTERNAL_SERVER_ERROR;
    }

    ngx_memzero(&cv, sizeof(ngx_http_complex_value_t));

    cv.value.data = p;
    p = ngx_sprintf(p, "%V\nworker pid: %P, requests in this worker: %ui\n",
                    &text, ngx_pid, ngx_http_hello_learning_requests);
    cv.value.len = p - cv.value.data;

    h = ngx_list_push(&r->headers_out.headers);
    if (h == NULL) {
        return NGX_HTTP_INTERNAL_SERVER_ERROR;
    }

    h->hash = 1;
    h->next = NULL;
    ngx_str_set(&h->key, "X-Hello-Learning");
    ngx_str_set(&h->value, "1");

    return ngx_http_send_response(r, NGX_HTTP_OK,
                                  &ngx_http_hello_learning_type, &cv);
}


static void *
ngx_http_hello_learning_create_loc_conf(ngx_conf_t *cf)
{
    ngx_http_hello_learning_loc_conf_t  *conf;

    conf = ngx_pcalloc(cf->pool, sizeof(ngx_http_hello_learning_loc_conf_t));
    if (conf == NULL) {
        return NULL;
    }

    conf->text = NGX_CONF_UNSET_PTR;

    return conf;
}


static char *
ngx_http_hello_learning_merge_loc_conf(ngx_conf_t *cf, void *parent,
    void *child)
{
    ngx_http_hello_learning_loc_conf_t  *prev = parent;
    ngx_http_hello_learning_loc_conf_t  *conf = child;

    ngx_conf_merge_ptr_value(conf->text, prev->text, NULL);

    return NGX_CONF_OK;
}


static char *
ngx_http_hello_learning(ngx_conf_t *cf, ngx_command_t *cmd, void *conf)
{
    char                      *rv;
    ngx_http_core_loc_conf_t  *clcf;

    rv = ngx_http_set_complex_value_slot(cf, cmd, conf);

    if (rv != NGX_CONF_OK) {
        return rv;
    }

    /* make this location's content phase call our handler */
    clcf = ngx_http_conf_get_module_loc_conf(cf, ngx_http_core_module);
    clcf->handler = ngx_http_hello_learning_handler;

    return NGX_CONF_OK;
}
