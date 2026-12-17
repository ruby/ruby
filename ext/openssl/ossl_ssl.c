/*
 * 'OpenSSL for Ruby' project
 * Copyright (C) 2000-2002  GOTOU Yuuzou <gotoyuzo@notwork.org>
 * Copyright (C) 2001-2002  Michal Rokos <m.rokos@sh.cvut.cz>
 * Copyright (C) 2001-2007  Technorama Ltd. <oss-ruby@technorama.net>
 * All rights reserved.
 */
/*
 * This program is licensed under the same licence as Ruby.
 * (See the file 'COPYING'.)
 */
#include "ossl.h"

#ifndef OPENSSL_NO_SOCK
#define numberof(ary) (int)(sizeof(ary)/sizeof((ary)[0]))

#if !defined(OPENSSL_NO_NEXTPROTONEG) && !OSSL_IS_LIBRESSL
# define OSSL_USE_NEXTPROTONEG
#endif

/* SSLContext.dtls and DTLSSocket need SSL_get_event_timeout() (OpenSSL 3.2) */
#if defined(HAVE_SSL_GET_EVENT_TIMEOUT) && !defined(OPENSSL_NO_DTLS)
# define OSSL_USE_DTLS
#endif

/* The "use_srtp" extension is only used by DTLS */
#if defined(OSSL_USE_DTLS) && !defined(OPENSSL_NO_SRTP)
# define OSSL_USE_SRTP
#endif

#ifdef _WIN32
#  define TO_SOCKET(s) _get_osfhandle(s)
#else
#  define TO_SOCKET(s) (s)
#endif

#define OSSL_FL_IN_USE FL_USER0

#define GetSSLCTX(obj, ctx) do { \
    TypedData_Get_Struct((obj), SSL_CTX, &ossl_sslctx_type, (ctx)); \
} while (0)

VALUE mSSL;
static VALUE eSSLError;
static VALUE cSSLContext;
VALUE cSSLSocket;
#ifdef OSSL_USE_DTLS
static VALUE cDTLSSocket;
#endif

static VALUE eSSLErrorWaitReadable;
static VALUE eSSLErrorWaitWritable;

static ID id_call, id_npn_protocols_encoded, id_each, id_original_context,
          id_io, id_read_nonblock, id_write_nonblock, id_bio_rbuf, id_bio_wbuf;
static VALUE sym_wait_readable, sym_wait_writable;

static ID id_i_cert_store, id_i_ca_file, id_i_ca_path, id_i_verify_mode,
          id_i_verify_depth, id_i_verify_callback, id_i_client_ca,
          id_i_renegotiation_cb, id_i_cert, id_i_key, id_i_extra_chain_cert,
          id_i_client_cert_cb, id_i_timeout,
          id_i_session_id_context, id_i_session_get_cb, id_i_session_new_cb,
          id_i_session_remove_cb, id_i_npn_select_cb, id_i_npn_protocols,
          id_i_alpn_select_cb, id_i_alpn_protocols, id_i_servername_cb,
          id_i_verify_hostname, id_i_keylog_cb, id_i_tmp_dh_callback;
static ID id_i_context, id_i_hostname, id_i_sync_close;

static int ossl_ssl_ex_ptr_idx;
static int ossl_sslctx_ex_ptr_idx;

static BIO_METHOD *ossl_ssl_bio_meth;
static VALUE nonblock_kwargs;

static void
ossl_sslctx_mark(void *ptr)
{
    SSL_CTX *ctx = ptr;
    rb_gc_mark_movable((VALUE)SSL_CTX_get_ex_data(ctx, ossl_sslctx_ex_ptr_idx));
}

static void
ossl_sslctx_free(void *ptr)
{
    SSL_CTX_free(ptr);
}

static void
ossl_sslctx_compact(void *ptr)
{
    SSL_CTX *ctx = ptr;
    VALUE self = (VALUE)SSL_CTX_get_ex_data(ctx, ossl_sslctx_ex_ptr_idx);
    if (self) {
        (void)SSL_CTX_set_ex_data(ctx, ossl_sslctx_ex_ptr_idx,
                                  (void *)rb_gc_location(self));
    }
}

static const rb_data_type_t ossl_sslctx_type = {
    .wrap_struct_name = "OpenSSL/SSL/CTX",
    .function = {
        .dmark = ossl_sslctx_mark,
        .dfree = ossl_sslctx_free,
        .dcompact = ossl_sslctx_compact,
    },
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED,
};

static VALUE
sslctx_alloc(VALUE klass, const SSL_METHOD *method)
{
    SSL_CTX *ctx;
    long mode = 0 |
        SSL_MODE_ENABLE_PARTIAL_WRITE |
        SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER |
        SSL_MODE_RELEASE_BUFFERS;
    VALUE obj;

    obj = TypedData_Wrap_Struct(klass, &ossl_sslctx_type, 0);
    ctx = SSL_CTX_new(method);
    if (!ctx) {
        ossl_raise(eSSLError, "SSL_CTX_new");
    }
    SSL_CTX_set_mode(ctx, mode);
    SSL_CTX_set_dh_auto(ctx, 1);
    RTYPEDDATA_DATA(obj) = ctx;
    if (!SSL_CTX_set_ex_data(ctx, ossl_sslctx_ex_ptr_idx, (void *)obj))
        ossl_raise(eSSLError, "SSL_CTX_set_ex_data");

    return obj;
}

static VALUE
ossl_sslctx_s_alloc(VALUE klass)
{
    return sslctx_alloc(klass, TLS_method());
}

#ifdef OSSL_USE_DTLS
/*
 * call-seq:
 *    SSLContext.dtls -> ctx
 *
 * Creates a new SSLContext for DTLS, for use with DTLSSocket.
 *
 * #min_version= and #max_version= take the DTLS versions, such as
 * OpenSSL::SSL::DTLS1_2_VERSION or +:DTLS1_2+.
 */
static VALUE
ossl_sslctx_s_dtls(VALUE klass)
{
    /* The SSL_METHOD is given to SSL_CTX_new(), so this cannot use .new */
    VALUE obj = sslctx_alloc(klass, DTLS_method());

    rb_obj_call_init(obj, 0, NULL);
    return obj;
}
#endif

static void ssl_unset_fd_if_closed(const SSL *ssl);

static int
ssl_cb_call(const SSL *ssl, VALUE (*func)(VALUE args), VALUE args, VALUE *ret)
{
    struct ossl_err_state es;
    int state;

    if (ossl_cb_state_get()) {
        *ret = Qnil;
        return 0;
    }
    ossl_err_state_save(&es);
    *ret = rb_protect(func, args, &state);
    ssl_unset_fd_if_closed(ssl);
    ossl_err_state_restore(&es);
    if (state) {
        ossl_cb_state_set(state);
        return 0;
    }
    return 1;
}

struct client_cert_cb_args {
    SSL *ssl;
    X509 **x509;
    EVP_PKEY **pkey;
};

static VALUE
ossl_call_client_cert_cb(VALUE args_)
{
    struct client_cert_cb_args *args = (struct client_cert_cb_args *)args_;
    VALUE obj, ctx_obj, cb, ary, cert, key;
    X509 *x509;
    EVP_PKEY *pkey;

    obj = (VALUE)SSL_get_ex_data(args->ssl, ossl_ssl_ex_ptr_idx);
    ctx_obj = rb_attr_get(obj, id_i_context);
    cb = rb_attr_get(ctx_obj, id_i_client_cert_cb);
    if (NIL_P(cb))
        return Qnil;

    ary = rb_funcall(cb, id_call, 1, obj);
    if (NIL_P(ary))
        return Qnil;
    ary = rb_check_array_type(ary);
    if (NIL_P(ary) || RARRAY_LEN(ary) != 2) {
        rb_raise(rb_eTypeError,
                 "client_cert_cb must return either nil or [cert, key]");
    }

    x509 = GetX509CertPtr(cert = rb_ary_entry(ary, 0));
    pkey = GetPrivPKeyPtr(key = rb_ary_entry(ary, 1));
    if (!X509_check_private_key(x509, pkey))
        ossl_raise(eSSLError, "X509_check_private_key");
    if (!X509_up_ref(x509))
        ossl_raise(eSSLError, "X509_up_ref");
    if (!EVP_PKEY_up_ref(pkey)) {
        X509_free(x509);
        ossl_raise(eSSLError, "EVP_PKEY_up_ref");
    }
    RB_GC_GUARD(cert);
    RB_GC_GUARD(key);

    *args->x509 = x509;
    *args->pkey = pkey;
    return Qtrue;
}

static int
ossl_client_cert_cb(SSL *ssl, X509 **x509, EVP_PKEY **pkey)
{
    struct client_cert_cb_args args = { ssl, x509, pkey };
    VALUE ret;

    if (!ssl_cb_call(ssl, ossl_call_client_cert_cb, (VALUE)&args, &ret))
        return -1;
    return RTEST(ret);
}

#if !defined(OPENSSL_NO_DH)
struct tmp_dh_callback_args {
    VALUE ssl_obj;
    int is_export;
    int keylength;
};

static VALUE
ossl_call_tmp_dh_callback(VALUE arg)
{
    struct tmp_dh_callback_args *args = (struct tmp_dh_callback_args *)arg;
    VALUE ctx_obj, cb, obj;
    const DH *dh;

    ctx_obj = rb_attr_get(args->ssl_obj, id_i_context);
    cb = rb_attr_get(ctx_obj, id_i_tmp_dh_callback);
    if (NIL_P(cb))
        return (VALUE)NULL;

    obj = rb_funcall(cb, id_call, 3, args->ssl_obj, INT2NUM(args->is_export),
                     INT2NUM(args->keylength));
    // TODO: We should riase if obj is not DH
    dh = EVP_PKEY_get0_DH(GetPKeyPtr(obj));
    if (!dh)
        ossl_clear_error();

    return (VALUE)dh;
}

static DH *
ossl_tmp_dh_callback(SSL *ssl, int is_export, int keylength)
{
    VALUE rb_ssl = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    struct tmp_dh_callback_args args = {rb_ssl, is_export, keylength};
    VALUE ret;

    if (!ssl_cb_call(ssl, ossl_call_tmp_dh_callback, (VALUE)&args, &ret))
        return NULL;
    return (DH *)ret;
}
#endif /* OPENSSL_NO_DH */

static VALUE
call_verify_certificate_identity(VALUE ctx_v)
{
    X509_STORE_CTX *ctx = (X509_STORE_CTX *)ctx_v;
    SSL *ssl;
    VALUE ssl_obj, hostname, cert_obj;

    ssl = X509_STORE_CTX_get_ex_data(ctx, SSL_get_ex_data_X509_STORE_CTX_idx());
    ssl_obj = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    hostname = rb_attr_get(ssl_obj, id_i_hostname);

    if (!RTEST(hostname)) {
        rb_warning("verify_hostname requires hostname to be set");
        return Qtrue;
    }

    cert_obj = ossl_x509_new(X509_STORE_CTX_get_current_cert(ctx));
    return rb_funcall(mSSL, rb_intern("verify_certificate_identity"), 2,
                      cert_obj, hostname);
}

static int
ossl_ssl_verify_callback(int preverify_ok, X509_STORE_CTX *ctx)
{
    VALUE cb, ssl_obj, sslctx_obj, verify_hostname, ret;
    SSL *ssl;
    int ok;

    ssl = X509_STORE_CTX_get_ex_data(ctx, SSL_get_ex_data_X509_STORE_CTX_idx());
    ssl_obj = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    sslctx_obj = rb_attr_get(ssl_obj, id_i_context);
    cb = rb_attr_get(sslctx_obj, id_i_verify_callback);
    verify_hostname = rb_attr_get(sslctx_obj, id_i_verify_hostname);

    if (preverify_ok && RTEST(verify_hostname) && !SSL_is_server(ssl) &&
        !X509_STORE_CTX_get_error_depth(ctx)) {
        if (!ssl_cb_call(ssl, call_verify_certificate_identity, (VALUE)ctx,
                         &ret))
            return 0;
        if (ret != Qtrue) {
            preverify_ok = 0;
            X509_STORE_CTX_set_error(ctx, X509_V_ERR_HOSTNAME_MISMATCH);
        }
    }

    ok = ossl_verify_cb_call(cb, preverify_ok, ctx);
    ssl_unset_fd_if_closed(ssl);
    return ok;
}

struct sess_get_cb_args {
    SSL *ssl;
    const unsigned char *data;
    int len;
};

static VALUE
ossl_call_session_get_cb(VALUE args_)
{
    struct sess_get_cb_args *args = (struct sess_get_cb_args *)args_;
    VALUE ssl_obj, sslctx_obj, cb, session_id, ret;
    SSL_SESSION *sess;

    ssl_obj = (VALUE)SSL_get_ex_data(args->ssl, ossl_ssl_ex_ptr_idx);
    sslctx_obj = rb_attr_get(ssl_obj, id_i_context);
    cb = rb_attr_get(sslctx_obj, id_i_session_get_cb);
    if (NIL_P(cb))
        return (VALUE)NULL;

    session_id = rb_str_new((const char *)args->data, args->len);
    ret = rb_funcall(cb, id_call, 1, rb_assoc_new(ssl_obj, session_id));
    if (NIL_P(ret))
        return (VALUE)NULL;
    // XXX: Should we raise if ret is not a Session?
    if (!rb_obj_is_instance_of(ret, cSSLSession))
        return (VALUE)NULL;

    GetSSLSession(ret, sess);
    return (VALUE)sess;
}

static SSL_SESSION *
ossl_sslctx_session_get_cb(SSL *ssl, const unsigned char *buf, int len, int *copy)
{
    struct sess_get_cb_args args = { ssl, buf, len };
    VALUE ret;

    OSSL_Debug("SSL SESSION get callback entered");
    if (!ssl_cb_call(ssl, ossl_call_session_get_cb, (VALUE)&args, &ret))
        return NULL;
    if (!ret)
        return NULL;
    *copy = 1;
    return (SSL_SESSION *)ret;
}

struct sess_new_cb_args {
    SSL *ssl;
    SSL_SESSION *sess;
};

static VALUE
ossl_call_session_new_cb(VALUE args_)
{
    struct sess_new_cb_args *args = (struct sess_new_cb_args *)args_;
    VALUE ssl_obj, sslctx_obj, cb, sess_obj;

    ssl_obj = (VALUE)SSL_get_ex_data(args->ssl, ossl_ssl_ex_ptr_idx);
    sslctx_obj = rb_attr_get(ssl_obj, id_i_context);
    cb = rb_attr_get(sslctx_obj, id_i_session_new_cb);
    if (NIL_P(cb)) return Qnil;

    sess_obj = rb_obj_alloc(cSSLSession);
    if (!SSL_SESSION_up_ref(args->sess))
        ossl_raise(eSSLError, "SSL_SESSION_up_ref");
    RTYPEDDATA_DATA(sess_obj) = args->sess;

    rb_funcall(cb, id_call, 1, rb_assoc_new(ssl_obj, sess_obj));
    return Qnil;
}

/* return 1 normal.  return 0 removes the session */
static int
ossl_sslctx_session_new_cb(SSL *ssl, SSL_SESSION *sess)
{
    struct sess_new_cb_args args = { ssl, sess };
    VALUE ret;

    OSSL_Debug("SSL SESSION new callback entered");
    (void)ssl_cb_call(ssl, ossl_call_session_new_cb, (VALUE)&args, &ret);

    /*
     * return 0 which means to OpenSSL that the session is still
     * valid (since we created Ruby Session object) and was not freed by us
     * with SSL_SESSION_free(). Call SSLContext#session_remove(sess) in
     * session_new_cb block if you don't want OpenSSL to cache the session
     * internally.
     */
    return 0;
}

#if !OSSL_IS_LIBRESSL
/*
 * It is only compatible with OpenSSL >= 1.1.1. Even if LibreSSL implements
 * SSL_CTX_set_keylog_callback() from v3.4.2, it does nothing (see
 * https://github.com/libressl-portable/openbsd/commit/648d39f0f035835d0653342d139883b9661e9cb6).
 */

struct ossl_call_keylog_cb_args {
    VALUE ssl_obj;
    const char * line;
};

static VALUE
ossl_call_keylog_cb(VALUE args_v)
{
    VALUE sslctx_obj, cb, line_v;
    struct ossl_call_keylog_cb_args *args = (struct ossl_call_keylog_cb_args *) args_v;

    sslctx_obj = rb_attr_get(args->ssl_obj, id_i_context);

    cb = rb_attr_get(sslctx_obj, id_i_keylog_cb);
    if (NIL_P(cb)) return Qnil;

    line_v = rb_str_new_cstr(args->line);

    return rb_funcall(cb, id_call, 2, args->ssl_obj, line_v);
}

static void
ossl_sslctx_keylog_cb(const SSL *ssl, const char *line)
{
    VALUE ssl_obj, ret;
    struct ossl_call_keylog_cb_args args;

    OSSL_Debug("SSL keylog callback entered");

    ssl_obj = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    args.ssl_obj = ssl_obj;
    args.line = line;

    (void)ssl_cb_call(ssl, ossl_call_keylog_cb, (VALUE)&args, &ret);
}
#endif

struct sess_remove_cb_args {
    SSL_CTX *ctx;
    SSL_SESSION *sess;
};

static VALUE
ossl_call_session_remove_cb(VALUE args_)
{
    struct sess_remove_cb_args *args = (struct sess_remove_cb_args *)args_;
    VALUE sslctx_obj, cb, sess_obj;

    sslctx_obj = (VALUE)SSL_CTX_get_ex_data(args->ctx, ossl_sslctx_ex_ptr_idx);
    cb = rb_attr_get(sslctx_obj, id_i_session_remove_cb);
    if (NIL_P(cb)) return Qnil;

    sess_obj = rb_obj_alloc(cSSLSession);
    if (!SSL_SESSION_up_ref(args->sess))
        ossl_raise(eSSLError, "SSL_SESSION_up_ref");
    RTYPEDDATA_DATA(sess_obj) = args->sess;

    rb_funcall(cb, id_call, 1, rb_assoc_new(sslctx_obj, sess_obj));
    return Qnil;
}

static void
ossl_sslctx_session_remove_cb(SSL_CTX *ctx, SSL_SESSION *sess)
{
    struct sess_remove_cb_args args = { ctx, sess };
    struct ossl_err_state es;

    /*
     * This callback is also called for all sessions in the internal store
     * when SSL_CTX_free() is called.
     */
    if (rb_during_gc())
        return;

    OSSL_Debug("SSL SESSION remove callback entered");
    ossl_err_state_save(&es);
    ossl_suppress(ossl_call_session_remove_cb, (VALUE)&args);
    ossl_err_state_restore(&es);
}

static VALUE
ossl_sslctx_add_extra_chain_cert_i(RB_BLOCK_CALL_FUNC_ARGLIST(i, arg))
{
    X509 *x509;
    SSL_CTX *ctx;

    GetSSLCTX(arg, ctx);
    x509 = DupX509CertPtr(i);
    if (!SSL_CTX_add_extra_chain_cert(ctx, x509)) {
        X509_free(x509);
        ossl_raise(eSSLError, "SSL_CTX_add_extra_chain_cert");
    }

    return i;
}

static VALUE ossl_sslctx_setup(VALUE self);

static VALUE
ossl_call_servername_cb(VALUE arg)
{
    SSL *ssl = (void *)arg;
    const char *servername = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (!servername)
        return Qnil;

    VALUE ssl_obj = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    VALUE sslctx_obj = rb_attr_get(ssl_obj, id_i_context);
    VALUE cb = rb_attr_get(sslctx_obj, id_i_servername_cb);
    VALUE ary = rb_assoc_new(ssl_obj, rb_str_new_cstr(servername));

    VALUE ret_obj = rb_funcallv(cb, id_call, 1, &ary);
    if (rb_obj_is_kind_of(ret_obj, cSSLContext)) {
        SSL_CTX *ctx2;
        ossl_sslctx_setup(ret_obj);
        GetSSLCTX(ret_obj, ctx2);
        if (!SSL_set_SSL_CTX(ssl, ctx2))
            ossl_raise(eSSLError, "SSL_set_SSL_CTX");
        rb_ivar_set(ssl_obj, id_i_context, ret_obj);
    } else if (!NIL_P(ret_obj)) {
        ossl_raise(rb_eArgError, "servername_cb must return an "
                   "OpenSSL::SSL::SSLContext object or nil");
    }

    return Qnil;
}

static int
ssl_servername_cb(SSL *ssl, int *ad, void *arg)
{
    VALUE ret;

    if (!ssl_cb_call(ssl, ossl_call_servername_cb, (VALUE)ssl, &ret))
        return SSL_TLSEXT_ERR_ALERT_FATAL;

    return SSL_TLSEXT_ERR_OK;
}

struct info_cb_args {
    const SSL *ssl;
    int where;
    int val;
};

static VALUE
call_renegotiation_cb(VALUE args_)
{
    struct info_cb_args *args = (struct info_cb_args *)args_;
    VALUE ssl_obj = (VALUE)SSL_get_ex_data(args->ssl, ossl_ssl_ex_ptr_idx);
    VALUE sslctx_obj = rb_attr_get(ssl_obj, id_i_context);
    VALUE cb = rb_attr_get(sslctx_obj, id_i_renegotiation_cb);
    if (NIL_P(cb))
        return Qnil;

    return rb_funcall(cb, id_call, 1, ssl_obj);
}

/* This function may serve as the entry point to support further callbacks. */
static void
ssl_info_cb(const SSL *ssl, int where, int val)
{
    struct info_cb_args args = { ssl, where, val };
    VALUE ret;

    if (where & SSL_CB_HANDSHAKE_START && SSL_is_server(ssl)) {
        (void)ssl_cb_call(ssl, call_renegotiation_cb, (VALUE)&args, &ret);
    }
}

static VALUE
ssl_npn_encode_protocol_i(RB_BLOCK_CALL_FUNC_ARGLIST(cur, encoded))
{
    int len;
    char len_byte;

    StringValue(cur);
    len = RSTRING_LENINT(cur);
    if (len < 1 || len > 255)
        ossl_raise(eSSLError, "Advertised protocol must have length 1..255");
    /* Encode the length byte */
    len_byte = len;
    rb_str_buf_cat(encoded, &len_byte, 1);
    rb_str_buf_cat(encoded, RSTRING_PTR(cur), len);
    return Qnil;
}

static VALUE
ssl_encode_npn_protocols(VALUE protocols)
{
    VALUE encoded = rb_str_new(NULL, 0);
    rb_block_call(protocols, id_each, 0, 0, ssl_npn_encode_protocol_i, encoded);
    return encoded;
}

struct npn_select_cb_common_args {
    VALUE cb;
    const unsigned char *in;
    unsigned inlen;
};

static VALUE
npn_select_cb_common_i(VALUE tmp)
{
    struct npn_select_cb_common_args *args = (void *)tmp;
    const unsigned char *in = args->in, *in_end = in + args->inlen;
    unsigned char l;
    rb_len_t len;
    VALUE selected, protocols = rb_ary_new();

    /* assume OpenSSL verifies this format */
    /* The format is len_1|proto_1|...|len_n|proto_n */
    while (in < in_end) {
        l = *in++;
        rb_ary_push(protocols, rb_str_new((const char *)in, l));
        in += l;
    }

    selected = rb_funcallv(args->cb, id_call, 1, &protocols);
    StringValue(selected);
    len = RSTRING_LEN(selected);
    if (len < 1 || len >= 256) {
        ossl_raise(eSSLError, "Selected protocol name must have length 1..255");
    }

    return selected;
}

static int
ssl_npn_select_cb_common(SSL *ssl, VALUE cb, const unsigned char **out,
                         unsigned char *outlen, const unsigned char *in,
                         unsigned int inlen)
{
    VALUE selected;
    struct npn_select_cb_common_args args;

    args.cb = cb;
    args.in = in;
    args.inlen = inlen;

    if (!ssl_cb_call(ssl, npn_select_cb_common_i, (VALUE)&args, &selected))
        return SSL_TLSEXT_ERR_ALERT_FATAL;

    *out = (unsigned char *)RSTRING_PTR(selected);
    *outlen = (unsigned char)RSTRING_LEN(selected);

    return SSL_TLSEXT_ERR_OK;
}

static VALUE
ossl_sslctx_obj_from_ssl(const SSL *ssl)
{
    SSL_CTX *ctx = SSL_get_SSL_CTX(ssl);

    return (VALUE)SSL_CTX_get_ex_data(ctx, ossl_sslctx_ex_ptr_idx);
}

#ifdef OSSL_USE_NEXTPROTONEG
static int
ssl_npn_advertise_cb(SSL *ssl, const unsigned char **out, unsigned int *outlen,
                     void *arg)
{
    VALUE protocols = rb_attr_get(ossl_sslctx_obj_from_ssl(ssl),
                                  id_npn_protocols_encoded);

    *out = (const unsigned char *) RSTRING_PTR(protocols);
    *outlen = RSTRING_LENINT(protocols);

    return SSL_TLSEXT_ERR_OK;
}

static int
ssl_npn_select_cb(SSL *ssl, unsigned char **out, unsigned char *outlen,
                  const unsigned char *in, unsigned int inlen, void *arg)
{
    VALUE sslctx_obj, cb;

    sslctx_obj = ossl_sslctx_obj_from_ssl(ssl);
    cb = rb_attr_get(sslctx_obj, id_i_npn_select_cb);

    return ssl_npn_select_cb_common(ssl, cb, (const unsigned char **)out,
                                    outlen, in, inlen);
}
#endif

static int
ssl_alpn_select_cb(SSL *ssl, const unsigned char **out, unsigned char *outlen,
                   const unsigned char *in, unsigned int inlen, void *arg)
{
    VALUE sslctx_obj, cb;

    sslctx_obj = ossl_sslctx_obj_from_ssl(ssl);
    cb = rb_attr_get(sslctx_obj, id_i_alpn_select_cb);

    return ssl_npn_select_cb_common(ssl, cb, out, outlen, in, inlen);
}

/*
 * call-seq:
 *    ctx.options -> integer
 *
 * Gets various \OpenSSL options.
 */
static VALUE
ossl_sslctx_get_options(VALUE self)
{
    SSL_CTX *ctx;
    GetSSLCTX(self, ctx);

    /*
     * SSL_CTX_get_options() returns different types in libssl variants, and
     * we want to treat them as a non-negative Integer in Ruby:
     *   - uint64_t in OpenSSL >= 3
     *   - unsigned long in OpenSSL >= 1.1
     *   - long in OpenSSL <= 1.0.2 and LibreSSL 4.3 (latest), with all 32 bits
     *     used for options.
     *   - uint32_t in AWS-LC 5.0.0 (latest)
     */
#ifdef OSSL_SIZEOF_SSL_OPTIONS_IS_8
    return UINT64T2NUM((uint64_t)SSL_CTX_get_options(ctx));
#else
    return UINT2NUM((uint32_t)SSL_CTX_get_options(ctx));
#endif
}

/*
 * call-seq:
 *    ctx.options = integer
 *
 * Sets various \OpenSSL options. The options are a bit field and can be
 * combined with the bitwise OR operator (<tt>|</tt>). Available options are
 * defined as constants in OpenSSL::SSL that begin with +OP_+.
 *
 * For backwards compatibility, passing +nil+ has the same effect as passing
 * OpenSSL::SSL::OP_ALL.
 *
 * See also man page SSL_CTX_set_options(3).
 */
static VALUE
ossl_sslctx_set_options(VALUE self, VALUE options)
{
    SSL_CTX *ctx;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);

#ifdef OSSL_SIZEOF_SSL_OPTIONS_IS_8
    uint64_t opts = NIL_P(options) ? SSL_OP_ALL : NUM2UINT64T(options);
#else
    uint32_t opts = NIL_P(options) ? SSL_OP_ALL : NUM2UINT(options);
#endif
    SSL_CTX_clear_options(ctx, SSL_CTX_get_options(ctx));
    SSL_CTX_set_options(ctx, opts);

    return self;
}

/*
 * call-seq:
 *    ctx.setup => Qtrue # first time
 *    ctx.setup => nil # thereafter
 *
 * This method is called automatically when a new SSLSocket is created.
 * However, it is not thread-safe and must be called before creating
 * SSLSocket objects in a multi-threaded program.
 */
static VALUE
ossl_sslctx_setup(VALUE self)
{
    SSL_CTX *ctx;
    X509 *cert = NULL, *client_ca = NULL;
    EVP_PKEY *key = NULL;
    const char *ca_path_cstr, *ca_file_cstr;
    int verify_mode;
    rb_len_t i;
    VALUE val, ca_file, ca_path;

    if(OBJ_FROZEN(self)) return Qnil;
    GetSSLCTX(self, ctx);

#if !defined(OPENSSL_NO_DH)
    if (!NIL_P(rb_attr_get(self, id_i_tmp_dh_callback))) {
        SSL_CTX_set_tmp_dh_callback(ctx, ossl_tmp_dh_callback);
        SSL_CTX_set_dh_auto(ctx, 0);
    }
#endif

#if !defined(OPENSSL_IS_AWSLC) /* AWS-LC has no support for TLS 1.3 PHA. */
    SSL_CTX_set_post_handshake_auth(ctx, 1);
#endif

    ca_file = rb_attr_get(self, id_i_ca_file);
    ca_path = rb_attr_get(self, id_i_ca_path);

    val = rb_attr_get(self, id_i_cert_store);
    if (!NIL_P(val)) {
        X509_STORE *store = GetX509StorePtr(val); /* NO NEED TO DUP */
        SSL_CTX_set_cert_store(ctx, store);
        X509_STORE_up_ref(store);
        if (!NIL_P(ca_file) || !NIL_P(ca_path)) {
            rb_warn("setting ca_file or ca_path together with cert_store is"
                    " deprecated; use OpenSSL::X509::Store#add_file or"
                    " #add_path on the cert_store instead");
        }
    }

    if (!NIL_P(ca_file))
        StringValue(ca_file);
    if (!NIL_P(ca_path))
        StringValue(ca_path);
    ca_file_cstr = NIL_P(ca_file) ? NULL : StringValueCStr(ca_file);
    ca_path_cstr = NIL_P(ca_path) ? NULL : StringValueCStr(ca_path);
#ifdef HAVE_SSL_CTX_LOAD_VERIFY_FILE
    if (ca_file_cstr && !SSL_CTX_load_verify_file(ctx, ca_file_cstr))
        ossl_raise(eSSLError, "SSL_CTX_load_verify_file");
    if (ca_path_cstr && !SSL_CTX_load_verify_dir(ctx, ca_path_cstr))
        ossl_raise(eSSLError, "SSL_CTX_load_verify_dir");
#else
    if ((ca_file_cstr || ca_path_cstr) &&
        !SSL_CTX_load_verify_locations(ctx, ca_file_cstr, ca_path_cstr))
        ossl_raise(eSSLError, "SSL_CTX_load_verify_locations");
#endif

    val = rb_attr_get(self, id_i_extra_chain_cert);
    if(!NIL_P(val)){
        rb_block_call(val, rb_intern("each"), 0, 0, ossl_sslctx_add_extra_chain_cert_i, self);
    }

    /* private key may be bundled in certificate file. */
    val = rb_attr_get(self, id_i_cert);
    cert = NIL_P(val) ? NULL : GetX509CertPtr(val); /* NO DUP NEEDED */
    val = rb_attr_get(self, id_i_key);
    key = NIL_P(val) ? NULL : GetPrivPKeyPtr(val); /* NO DUP NEEDED */
    if (cert && key) {
        if (!SSL_CTX_use_certificate(ctx, cert)) {
            /* Adds a ref => Safe to FREE */
            ossl_raise(eSSLError, "SSL_CTX_use_certificate");
        }
        if (!SSL_CTX_use_PrivateKey(ctx, key)) {
            /* Adds a ref => Safe to FREE */
            ossl_raise(eSSLError, "SSL_CTX_use_PrivateKey");
        }
        if (!SSL_CTX_check_private_key(ctx)) {
            ossl_raise(eSSLError, "SSL_CTX_check_private_key");
        }
    }

    val = rb_attr_get(self, id_i_client_ca);
    if(!NIL_P(val)){
        if (RB_TYPE_P(val, T_ARRAY)) {
            for(i = 0; i < RARRAY_LEN(val); i++){
                client_ca = GetX509CertPtr(RARRAY_AREF(val, i));
                if (!SSL_CTX_add_client_CA(ctx, client_ca)){
                    /* Copies X509_NAME => FREE it. */
                    ossl_raise(eSSLError, "SSL_CTX_add_client_CA");
                }
            }
        }
        else{
            client_ca = GetX509CertPtr(val); /* NO DUP NEEDED. */
            if (!SSL_CTX_add_client_CA(ctx, client_ca)){
                /* Copies X509_NAME => FREE it. */
                ossl_raise(eSSLError, "SSL_CTX_add_client_CA");
            }
        }
    }

    val = rb_attr_get(self, id_i_verify_mode);
    verify_mode = NIL_P(val) ? SSL_VERIFY_NONE : NUM2INT(val);
    SSL_CTX_set_verify(ctx, verify_mode, ossl_ssl_verify_callback);
    if (RTEST(rb_attr_get(self, id_i_client_cert_cb)))
        SSL_CTX_set_client_cert_cb(ctx, ossl_client_cert_cb);

    val = rb_attr_get(self, id_i_timeout);
    if(!NIL_P(val)) SSL_CTX_set_timeout(ctx, NUM2LONG(val));

    val = rb_attr_get(self, id_i_verify_depth);
    if(!NIL_P(val)) SSL_CTX_set_verify_depth(ctx, NUM2INT(val));

    if (!NIL_P(rb_attr_get(self, id_i_renegotiation_cb)))
        SSL_CTX_set_info_callback(ctx, ssl_info_cb);

#ifdef OSSL_USE_NEXTPROTONEG
    val = rb_attr_get(self, id_i_npn_protocols);
    if (!NIL_P(val)) {
        VALUE encoded = ssl_encode_npn_protocols(val);
        rb_ivar_set(self, id_npn_protocols_encoded, encoded);
        SSL_CTX_set_next_protos_advertised_cb(ctx, ssl_npn_advertise_cb, NULL);
        OSSL_Debug("SSL NPN advertise callback added");
    }
    if (RTEST(rb_attr_get(self, id_i_npn_select_cb))) {
        SSL_CTX_set_next_proto_select_cb(ctx, ssl_npn_select_cb, NULL);
        OSSL_Debug("SSL NPN select callback added");
    }
#endif

    val = rb_attr_get(self, id_i_alpn_protocols);
    if (!NIL_P(val)) {
        VALUE rprotos = ssl_encode_npn_protocols(val);

        /* returns 0 on success */
        if (SSL_CTX_set_alpn_protos(ctx, (unsigned char *)RSTRING_PTR(rprotos),
                                    RSTRING_LENINT(rprotos)))
            ossl_raise(eSSLError, "SSL_CTX_set_alpn_protos");
        OSSL_Debug("SSL ALPN values added");
    }
    if (RTEST(rb_attr_get(self, id_i_alpn_select_cb))) {
        SSL_CTX_set_alpn_select_cb(ctx, ssl_alpn_select_cb, NULL);
        OSSL_Debug("SSL ALPN select callback added");
    }

    rb_obj_freeze(self);

    val = rb_attr_get(self, id_i_session_id_context);
    if (!NIL_P(val)){
        StringValue(val);
        if (!SSL_CTX_set_session_id_context(ctx, (unsigned char *)RSTRING_PTR(val),
                                            RSTRING_LENINT(val))){
            ossl_raise(eSSLError, "SSL_CTX_set_session_id_context");
        }
    }

    if (RTEST(rb_attr_get(self, id_i_session_get_cb))) {
        SSL_CTX_sess_set_get_cb(ctx, ossl_sslctx_session_get_cb);
        OSSL_Debug("SSL SESSION get callback added");
    }
    if (RTEST(rb_attr_get(self, id_i_session_new_cb))) {
        SSL_CTX_sess_set_new_cb(ctx, ossl_sslctx_session_new_cb);
        OSSL_Debug("SSL SESSION new callback added");
    }
    if (RTEST(rb_attr_get(self, id_i_session_remove_cb))) {
        SSL_CTX_sess_set_remove_cb(ctx, ossl_sslctx_session_remove_cb);
        OSSL_Debug("SSL SESSION remove callback added");
    }

    val = rb_attr_get(self, id_i_servername_cb);
    if (!NIL_P(val)) {
        SSL_CTX_set_tlsext_servername_callback(ctx, ssl_servername_cb);
        OSSL_Debug("SSL TLSEXT servername callback added");
    }

#if !OSSL_IS_LIBRESSL
    /*
     * It is only compatible with OpenSSL >= 1.1.1. Even if LibreSSL implements
     * SSL_CTX_set_keylog_callback() from v3.4.2, it does nothing (see
     * https://github.com/libressl-portable/openbsd/commit/648d39f0f035835d0653342d139883b9661e9cb6).
     */
    if (RTEST(rb_attr_get(self, id_i_keylog_cb))) {
        SSL_CTX_set_keylog_callback(ctx, ossl_sslctx_keylog_cb);
        OSSL_Debug("SSL keylog callback added");
    }
#endif

    return Qtrue;
}

static int
parse_proto_version(VALUE str)
{
    int i;
    static const struct {
        const char *name;
        int version;
    } map[] = {
        { "SSL2", SSL2_VERSION },
        { "SSL3", SSL3_VERSION },
        { "TLS1", TLS1_VERSION },
        { "TLS1_1", TLS1_1_VERSION },
        { "TLS1_2", TLS1_2_VERSION },
        { "TLS1_3", TLS1_3_VERSION },
        { "DTLS1", DTLS1_VERSION },
        { "DTLS1_2", DTLS1_2_VERSION },
#ifdef DTLS1_3_VERSION /* OpenSSL 4.1 */
        { "DTLS1_3", DTLS1_3_VERSION },
#endif
    };

    if (NIL_P(str))
        return 0;
    if (RB_INTEGER_TYPE_P(str))
        return NUM2INT(str);

    if (SYMBOL_P(str))
        str = rb_sym2str(str);
    StringValue(str);
    for (i = 0; i < numberof(map); i++)
        if ((size_t)RSTRING_LEN(str) == strlen(map[i].name) &&
            memcmp(map[i].name, RSTRING_PTR(str), RSTRING_LEN(str)) == 0)
            return map[i].version;
    rb_raise(rb_eArgError, "unrecognized version %+"PRIsVALUE, str);
}

/*
 * call-seq:
 *    ctx.min_version = OpenSSL::SSL::TLS1_2_VERSION
 *    ctx.min_version = :TLS1_2
 *    ctx.min_version = 0
 *    ctx.min_version = nil
 *
 * Sets the lower bound of the supported SSL/TLS protocol version range. The
 * version may be specified by an integer constant named
 * OpenSSL::SSL::*_VERSION or a Symbol. A value of +0+ or +nil+ leaves the
 * lower bound unspecified.
 *
 * See also #security_level=, which may further restrict the available protocol
 * versions.
 *
 * === Example
 *   ctx = OpenSSL::SSL::SSLContext.new
 *   ctx.min_version = OpenSSL::SSL::TLS1_1_VERSION
 *   ctx.max_version = OpenSSL::SSL::TLS1_2_VERSION
 *
 *   sock = OpenSSL::SSL::SSLSocket.new(tcp_sock, ctx)
 *   sock.connect # Initiates a connection using either TLS 1.1 or TLS 1.2
 */
static VALUE
ossl_sslctx_set_min_version(VALUE self, VALUE v)
{
    SSL_CTX *ctx;
    int version;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);
    version = parse_proto_version(v);

    if (!SSL_CTX_set_min_proto_version(ctx, version))
        ossl_raise(eSSLError, "SSL_CTX_set_min_proto_version");
    return v;
}

/*
 * call-seq:
 *    ssl.min_version = OpenSSL::SSL::TLS1_2_VERSION
 *    ssl.min_version = :TLS1_2
 *    ssl.min_version = 0
 *    ssl.min_version = nil
 *
 * Sets the lower bound of the supported SSL/TLS protocol version range for
 * this connection only. See SSLContext#min_version= for the possible values.
 */
static VALUE
ossl_ssl_set_min_version(VALUE self, VALUE v)
{
    SSL *ssl;
    int version;

    GetSSL(self, ssl);
    version = parse_proto_version(v);

    if (!SSL_set_min_proto_version(ssl, version))
        ossl_raise(eSSLError, "SSL_set_min_proto_version");
    return v;
}

/*
 * call-seq:
 *    ctx.max_version = OpenSSL::SSL::TLS1_2_VERSION
 *    ctx.max_version = :TLS1_2
 *    ctx.max_version = 0
 *    ctx.max_version = nil
 *
 * Sets the upper bound of the supported SSL/TLS protocol version range. See
 * #min_version= for the possible values.
 */
static VALUE
ossl_sslctx_set_max_version(VALUE self, VALUE v)
{
    SSL_CTX *ctx;
    int version;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);
    version = parse_proto_version(v);

    if (!SSL_CTX_set_max_proto_version(ctx, version))
        ossl_raise(eSSLError, "SSL_CTX_set_max_proto_version");
    return v;
}

/*
 * call-seq:
 *    ssl.max_version = OpenSSL::SSL::TLS1_2_VERSION
 *    ssl.max_version = :TLS1_2
 *    ssl.max_version = 0
 *    ssl.max_version = nil
 *
 * Sets the upper bound of the supported SSL/TLS protocol version range for
 * this connection only. See #min_version= for details.
 */
static VALUE
ossl_ssl_set_max_version(VALUE self, VALUE v)
{
    SSL *ssl;
    int version;

    GetSSL(self, ssl);
    version = parse_proto_version(v);

    if (!SSL_set_max_proto_version(ssl, version))
        ossl_raise(eSSLError, "SSL_set_max_proto_version");
    return v;
}

static VALUE
ossl_ssl_cipher_to_ary(const SSL_CIPHER *cipher)
{
    VALUE ary;
    int bits, alg_bits;

    ary = rb_ary_new2(4);
    rb_ary_push(ary, rb_str_new2(SSL_CIPHER_get_name(cipher)));
    rb_ary_push(ary, rb_str_new2(SSL_CIPHER_get_version(cipher)));
    bits = SSL_CIPHER_get_bits(cipher, &alg_bits);
    rb_ary_push(ary, INT2NUM(bits));
    rb_ary_push(ary, INT2NUM(alg_bits));

    return ary;
}

/*
 * call-seq:
 *    ctx.ciphers => [[name, version, bits, alg_bits], ...]
 *
 * The list of cipher suites configured for this context.
 */
static VALUE
ossl_sslctx_get_ciphers(VALUE self)
{
    SSL_CTX *ctx;
    STACK_OF(SSL_CIPHER) *ciphers;
    const SSL_CIPHER *cipher;
    VALUE ary;
    int i, num;

    GetSSLCTX(self, ctx);
    ciphers = SSL_CTX_get_ciphers(ctx);
    if (!ciphers)
        return rb_ary_new();

    num = sk_SSL_CIPHER_num(ciphers);
    ary = rb_ary_new2(num);
    for(i = 0; i < num; i++){
        cipher = sk_SSL_CIPHER_value(ciphers, i);
        rb_ary_push(ary, ossl_ssl_cipher_to_ary(cipher));
    }
    return ary;
}

static VALUE
build_cipher_string(VALUE v)
{
    VALUE str, elem;

    if (RB_TYPE_P(v, T_ARRAY)) {
        str = rb_str_new(0, 0);
        for (rb_len_t i = 0; i < RARRAY_LEN(v); i++) {
            elem = rb_ary_entry(v, i);
            if (RB_TYPE_P(elem, T_ARRAY)) elem = rb_ary_entry(elem, 0);
            elem = rb_String(elem);
            rb_str_append(str, elem);
            if (i < RARRAY_LEN(v)-1) rb_str_cat2(str, ":");
        }
    } else {
        str = v;
        StringValue(str);
    }

    return str;
}

/*
 * call-seq:
 *    ctx.ciphers = "cipher1:cipher2:..."
 *    ctx.ciphers = [name, ...]
 *    ctx.ciphers = [[name, version, bits, alg_bits], ...]
 *
 * Sets the list of available cipher suites for TLS 1.2 and below for this
 * context.
 *
 * Note in a server context some ciphers require the appropriate certificates.
 * For example, an RSA cipher suite can only be chosen when an RSA certificate
 * is available.
 *
 * This method does not affect TLS 1.3 connections. See also #ciphersuites=.
 */
static VALUE
ossl_sslctx_set_ciphers(VALUE self, VALUE v)
{
    SSL_CTX *ctx;
    VALUE str;

    rb_check_frozen(self);
    // Assigning nil is a no-op for compatibility
    if (NIL_P(v))
        return v;

    str = build_cipher_string(v);

    GetSSLCTX(self, ctx);
    if (!SSL_CTX_set_cipher_list(ctx, StringValueCStr(str)))
        ossl_raise(eSSLError, "SSL_CTX_set_cipher_list");

    return v;
}

/*
 * call-seq:
 *    ctx.ciphersuites = "cipher1:cipher2:..."
 *    ctx.ciphersuites = [name, ...]
 *
 * Sets the list of available TLS 1.3 cipher suites for this context.
 */
static VALUE
ossl_sslctx_set_ciphersuites(VALUE self, VALUE v)
{
    SSL_CTX *ctx;
    VALUE str;

    rb_check_frozen(self);
    // Assigning nil is a no-op for compatibility
    if (NIL_P(v))
        return v;

    str = build_cipher_string(v);

    GetSSLCTX(self, ctx);
    if (!SSL_CTX_set_ciphersuites(ctx, StringValueCStr(str)))
        ossl_raise(eSSLError, "SSL_CTX_set_ciphersuites");

    return v;
}

#ifdef HAVE_SSL_CTX_SET1_SIGALGS_LIST
/*
 * call-seq:
 *    ctx.sigalgs = "sigalg1:sigalg2:..."
 *
 * Sets the list of "supported signature algorithms" for this context.
 *
 * For a TLS client, the list is used in the "signature_algorithms" extension
 * in the ClientHello message. For a server, the list is used by OpenSSL to
 * determine the set of shared signature algorithms. OpenSSL will pick the most
 * appropriate one from it.
 *
 * See also the man page SSL_CTX_set1_sigalgs_list(3), and #client_sigalgs= for
 * the client authentication equivalent.
 *
 * === Example
 *   ctx.sigalgs = "ECDSA+SHA256:RSA+SHA256"
 */
static VALUE
ossl_sslctx_set_sigalgs(VALUE self, VALUE v)
{
    SSL_CTX *ctx;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);

    if (!SSL_CTX_set1_sigalgs_list(ctx, StringValueCStr(v)))
        ossl_raise(eSSLError, "SSL_CTX_set1_sigalgs_list");

    return v;
}
#endif

#ifdef HAVE_SSL_CTX_SET1_CLIENT_SIGALGS_LIST
/*
 * call-seq:
 *    ctx.client_sigalgs = "sigalg1:sigalg2:..."
 *
 * Sets the list of "supported signature algorithms" for client authentication
 * for this context.
 *
 * For a TLS server, the list is sent to the client as part of the
 * CertificateRequest message.
 *
 * See also the man page SSL_CTX_set1_client_sigalgs_list(3), and #sigalgs= for
 * the server authentication equivalent.
 */
static VALUE
ossl_sslctx_set_client_sigalgs(VALUE self, VALUE v)
{
    SSL_CTX *ctx;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);

    if (!SSL_CTX_set1_client_sigalgs_list(ctx, StringValueCStr(v)))
        ossl_raise(eSSLError, "SSL_CTX_set1_client_sigalgs_list");

    return v;
}
#endif

#ifndef OPENSSL_NO_DH
/*
 * call-seq:
 *    ctx.tmp_dh = pkey
 *
 * Sets DH parameters used for ephemeral DH key exchange. This is relevant for
 * servers only.
 *
 * +pkey+ is an instance of OpenSSL::PKey::DH. Note that key components
 * contained in the key object, if any, are ignored. The server will always
 * generate a new key pair for each handshake.
 *
 * Added in version 3.0. See also the man page SSL_CTX_set0_tmp_dh_pkey(3).
 *
 * === Example
 *   ctx = OpenSSL::SSL::SSLContext.new
 *   ctx.tmp_dh = OpenSSL::PKey::DH.generate(2048)
 *   Thread.new {
 *     ssl = OpenSSL::SSL::SSLSocket.new(tcp_svr.accept, ctx)
 *     ssl.accept
 *   }
 */
static VALUE
ossl_sslctx_set_tmp_dh(VALUE self, VALUE arg)
{
    SSL_CTX *ctx;
    EVP_PKEY *pkey;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);
    pkey = GetPKeyPtr(arg);

    if (EVP_PKEY_base_id(pkey) != EVP_PKEY_DH)
        rb_raise(eSSLError, "invalid pkey type %s (expected DH)",
                 OBJ_nid2sn(EVP_PKEY_base_id(pkey)));
#ifdef HAVE_SSL_CTX_SET0_TMP_DH_PKEY
    if (!SSL_CTX_set0_tmp_dh_pkey(ctx, pkey))
        ossl_raise(eSSLError, "SSL_CTX_set0_tmp_dh_pkey");
    EVP_PKEY_up_ref(pkey);
#else
    if (!SSL_CTX_set_tmp_dh(ctx, EVP_PKEY_get0_DH(pkey)))
        ossl_raise(eSSLError, "SSL_CTX_set_tmp_dh");
#endif

    // Turn off the "auto" DH parameters set by ossl_sslctx_s_alloc()
    SSL_CTX_set_dh_auto(ctx, 0);

    return arg;
}
#endif

/*
 * call-seq:
 *    ctx.groups = groups_list
 *    ctx.ecdh_curves = groups_list
 *
 * Sets the list of supported groups for key agreement for this context.
 *
 * For a TLS client, the list is directly used in the "supported_groups"
 * extension. For a server, the list is used by OpenSSL to determine the set of
 * shared supported groups. OpenSSL will pick the most appropriate one from it.
 *
 * #ecdh_curves= is a deprecated alias for #groups=.
 *
 * See also the man page SSL_CTX_set1_groups_list(3).
 *
 * === Example
 *   ctx1 = OpenSSL::SSL::SSLContext.new
 *   ctx1.groups = "X25519:P-256"
 *   Thread.new {
 *     ssl = OpenSSL::SSL::SSLSocket.new(tcp_svr.accept, ctx1)
 *     ssl.accept
 *   }
 *
 *   ctx2 = OpenSSL::SSL::SSLContext.new
 *   ctx2.groups = "P-256"
 *   cli = OpenSSL::SSL::SSLSocket.new(tcp_sock, ctx2)
 *   cli.connect
 *
 *   p cli.tmp_key.group.curve_name
 *   # => "prime256v1" (is an alias for NIST P-256)
 */
static VALUE
ossl_sslctx_set_groups(VALUE self, VALUE arg)
{
    SSL_CTX *ctx;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);
    StringValueCStr(arg);

    if (!SSL_CTX_set1_groups_list(ctx, RSTRING_PTR(arg)))
        ossl_raise(eSSLError, "SSL_CTX_set1_groups_list");
    return arg;
}

#ifdef OSSL_USE_SRTP
/*
 * call-seq:
 *    ctx.srtp_profiles = "profile1:profile2:..."
 *
 * Sets the list of SRTP protection profiles for the "use_srtp" extension
 * (RFC 5764) for this context. The list is only used by DTLS connections.
 * The profile selected during the handshake is returned by
 * DTLSSocket#srtp_profile.
 *
 * See also the man page SSL_CTX_set_tlsext_use_srtp(3).
 *
 * === Example
 *   ctx = OpenSSL::SSL::SSLContext.dtls
 *   ctx.srtp_profiles = "SRTP_AEAD_AES_128_GCM:SRTP_AES128_CM_SHA1_80"
 */
static VALUE
ossl_sslctx_set_srtp_profiles(VALUE self, VALUE v)
{
    SSL_CTX *ctx;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);

    /* returns 0 on success */
    if (SSL_CTX_set_tlsext_use_srtp(ctx, StringValueCStr(v)))
        ossl_raise(eSSLError, "SSL_CTX_set_tlsext_use_srtp");

    return v;
}
#endif

/*
 * call-seq:
 *    ctx.security_level -> Integer
 *
 * Returns the security level for the context.
 *
 * See also OpenSSL::SSL::SSLContext#security_level=.
 */
static VALUE
ossl_sslctx_get_security_level(VALUE self)
{
    SSL_CTX *ctx;

    GetSSLCTX(self, ctx);

    return INT2NUM(SSL_CTX_get_security_level(ctx));
}

/*
 * call-seq:
 *    ctx.security_level = integer
 *
 * Sets the security level for the context. OpenSSL limits parameters according
 * to the level. The "parameters" include: ciphersuites, curves, key sizes,
 * certificate signature algorithms, protocol version and so on. For example,
 * level 1 rejects parameters offering below 80 bits of security, such as
 * ciphersuites using MD5 for the MAC or RSA keys shorter than 1024 bits.
 *
 * Note that attempts to set such parameters with insufficient security are
 * also blocked. You need to lower the level first.
 *
 * This feature is not supported in OpenSSL < 1.1.0, and setting the level to
 * other than 0 will raise NotImplementedError. Level 0 means everything is
 * permitted, the same behavior as previous versions of OpenSSL.
 *
 * See the manpage of SSL_CTX_set_security_level(3) for details.
 */
static VALUE
ossl_sslctx_set_security_level(VALUE self, VALUE value)
{
    SSL_CTX *ctx;

    rb_check_frozen(self);
    GetSSLCTX(self, ctx);

    SSL_CTX_set_security_level(ctx, NUM2INT(value));

    return value;
}

#ifdef SSL_MODE_SEND_FALLBACK_SCSV
/*
 * call-seq:
 *    ctx.enable_fallback_scsv() => nil
 *
 * Activate TLS_FALLBACK_SCSV for this context.
 * See RFC 7507.
 */
static VALUE
ossl_sslctx_enable_fallback_scsv(VALUE self)
{
    SSL_CTX *ctx;

    GetSSLCTX(self, ctx);
    SSL_CTX_set_mode(ctx, SSL_MODE_SEND_FALLBACK_SCSV);

    return Qnil;
}
#endif

static void
get_cert_and_key(VALUE cert, VALUE key, X509 **x509, EVP_PKEY **pkey)
{
    EVP_PKEY *pub_pkey;

    *x509 = GetX509CertPtr(cert);
    *pkey = GetPrivPKeyPtr(key);

    /*
     * The reference counter is bumped, and decremented immediately.
     * X509_get0_pubkey() is only available in OpenSSL >= 1.1.0.
     */
    pub_pkey = X509_get_pubkey(*x509);
    EVP_PKEY_free(pub_pkey);
    if (!pub_pkey)
        rb_raise(rb_eArgError, "certificate does not contain public key");
    if (EVP_PKEY_eq(pub_pkey, *pkey) != 1)
        rb_raise(rb_eArgError, "public key mismatch");
}

/*
 * call-seq:
 *    ctx.add_certificate(certificate, pkey [, extra_certs]) -> self
 *
 * Adds a certificate to the context. _pkey_ must be a corresponding private
 * key with _certificate_.
 *
 * Multiple certificates with different public key type can be added by
 * repeated calls of this method, and OpenSSL will choose the most appropriate
 * certificate during the handshake.
 *
 * If a certificate with the same public key type was already added, the
 * earlier certificate and its extra certificates are replaced. If
 * _extra_certs_ is omitted, the earlier extra certificates are discarded.
 *
 * #cert=, #key=, and #extra_chain_cert= are old accessor methods for setting
 * certificate and internally call this method.
 *
 * === Parameters
 * _certificate_::
 *   A certificate. An instance of OpenSSL::X509::Certificate.
 * _pkey_::
 *   The private key for _certificate_. An instance of OpenSSL::PKey::PKey.
 * _extra_certs_::
 *   Optional. An array of OpenSSL::X509::Certificate. When sending a
 *   certificate chain, the certificates specified by this are sent following
 *   _certificate_, in the order in the array.
 *
 * === Example
 *   rsa_cert = OpenSSL::X509::Certificate.new(...)
 *   rsa_pkey = OpenSSL::PKey.read(...)
 *   ca_intermediate_cert = OpenSSL::X509::Certificate.new(...)
 *   ctx.add_certificate(rsa_cert, rsa_pkey, [ca_intermediate_cert])
 *
 *   ecdsa_cert = ...
 *   ecdsa_pkey = ...
 *   another_ca_cert = ...
 *   ctx.add_certificate(ecdsa_cert, ecdsa_pkey, [another_ca_cert])
 */
static VALUE
ossl_sslctx_add_certificate(int argc, VALUE *argv, VALUE self)
{
    VALUE cert, key, extra_chain_ary;
    SSL_CTX *ctx;
    X509 *x509;
    STACK_OF(X509) *extra_chain = NULL;
    EVP_PKEY *pkey;

    GetSSLCTX(self, ctx);
    rb_scan_args(argc, argv, "21", &cert, &key, &extra_chain_ary);
    rb_check_frozen(self);
    get_cert_and_key(cert, key, &x509, &pkey);

    if (argc >= 3)
        extra_chain = ossl_x509_ary2sk(extra_chain_ary);

    if (!SSL_CTX_use_certificate(ctx, x509)) {
        sk_X509_pop_free(extra_chain, X509_free);
        ossl_raise(eSSLError, "SSL_CTX_use_certificate");
    }
    if (!SSL_CTX_use_PrivateKey(ctx, pkey)) {
        sk_X509_pop_free(extra_chain, X509_free);
        ossl_raise(eSSLError, "SSL_CTX_use_PrivateKey");
    }
    if (!SSL_CTX_set0_chain(ctx, extra_chain)) {
        sk_X509_pop_free(extra_chain, X509_free);
        ossl_raise(eSSLError, "SSL_CTX_set0_chain");
    }
    return self;
}

/*
 * call-seq:
 *    ssl.add_certificate(certificate, pkey [, extra_certs]) -> self
 *
 * Adds a certificate to this connection only. See
 * SSLContext#add_certificate for details.
 */
static VALUE
ossl_ssl_add_certificate(int argc, VALUE *argv, VALUE self)
{
    VALUE cert, key, extra_chain_ary;
    SSL *ssl;
    X509 *x509;
    STACK_OF(X509) *extra_chain = NULL;
    EVP_PKEY *pkey;

    GetSSL(self, ssl);
    rb_scan_args(argc, argv, "21", &cert, &key, &extra_chain_ary);
    get_cert_and_key(cert, key, &x509, &pkey);

    if (argc >= 3)
        extra_chain = ossl_x509_ary2sk(extra_chain_ary);

    if (!SSL_use_certificate(ssl, x509)) {
        sk_X509_pop_free(extra_chain, X509_free);
        ossl_raise(eSSLError, "SSL_use_certificate");
    }
    if (!SSL_use_PrivateKey(ssl, pkey)) {
        sk_X509_pop_free(extra_chain, X509_free);
        ossl_raise(eSSLError, "SSL_use_PrivateKey");
    }
    if (!SSL_set0_chain(ssl, extra_chain)) {
        sk_X509_pop_free(extra_chain, X509_free);
        ossl_raise(eSSLError, "SSL_set0_chain");
    }
    return self;
}

/*
 *  call-seq:
 *     ctx.session_add(session) -> true | false
 *
 * Adds _session_ to the session cache.
 */
static VALUE
ossl_sslctx_session_add(VALUE self, VALUE arg)
{
    SSL_CTX *ctx;
    SSL_SESSION *sess;

    GetSSLCTX(self, ctx);
    GetSSLSession(arg, sess);

    return SSL_CTX_add_session(ctx, sess) == 1 ? Qtrue : Qfalse;
}

/*
 *  call-seq:
 *     ctx.session_remove(session) -> true | false
 *
 * Removes _session_ from the session cache.
 */
static VALUE
ossl_sslctx_session_remove(VALUE self, VALUE arg)
{
    SSL_CTX *ctx;
    SSL_SESSION *sess;

    GetSSLCTX(self, ctx);
    GetSSLSession(arg, sess);

    return SSL_CTX_remove_session(ctx, sess) == 1 ? Qtrue : Qfalse;
}

/*
 *  call-seq:
 *     ctx.session_cache_mode -> Integer
 *
 * The current session cache mode.
 */
static VALUE
ossl_sslctx_get_session_cache_mode(VALUE self)
{
    SSL_CTX *ctx;

    GetSSLCTX(self, ctx);

    return LONG2NUM(SSL_CTX_get_session_cache_mode(ctx));
}

/*
 *  call-seq:
 *     ctx.session_cache_mode=(integer) -> Integer
 *
 * Sets the SSL session cache mode.  Bitwise-or together the desired
 * SESSION_CACHE_* constants to set.  See SSL_CTX_set_session_cache_mode(3) for
 * details.
 */
static VALUE
ossl_sslctx_set_session_cache_mode(VALUE self, VALUE arg)
{
    SSL_CTX *ctx;

    GetSSLCTX(self, ctx);

    SSL_CTX_set_session_cache_mode(ctx, NUM2LONG(arg));

    return arg;
}

/*
 *  call-seq:
 *     ctx.session_cache_size -> Integer
 *
 * Returns the current session cache size.  Zero is used to represent an
 * unlimited cache size.
 */
static VALUE
ossl_sslctx_get_session_cache_size(VALUE self)
{
    SSL_CTX *ctx;

    GetSSLCTX(self, ctx);

    return LONG2NUM(SSL_CTX_sess_get_cache_size(ctx));
}

/*
 *  call-seq:
 *     ctx.session_cache_size=(integer) -> Integer
 *
 * Sets the session cache size.  Returns the previously valid session cache
 * size.  Zero is used to represent an unlimited session cache size.
 */
static VALUE
ossl_sslctx_set_session_cache_size(VALUE self, VALUE arg)
{
    SSL_CTX *ctx;

    GetSSLCTX(self, ctx);

    SSL_CTX_sess_set_cache_size(ctx, NUM2LONG(arg));

    return arg;
}

/*
 *  call-seq:
 *     ctx.session_cache_stats -> Hash
 *
 * Returns a Hash containing the following keys:
 *
 * :accept:: Number of started SSL/TLS handshakes in server mode
 * :accept_good:: Number of established SSL/TLS sessions in server mode
 * :accept_renegotiate:: Number of start renegotiations in server mode
 * :cache_full:: Number of sessions that were removed due to cache overflow
 * :cache_hits:: Number of successfully reused connections
 * :cache_misses:: Number of sessions proposed by clients that were not found
 *                 in the cache
 * :cache_num:: Number of sessions in the internal session cache
 * :cb_hits:: Number of sessions retrieved from the external cache in server
 *            mode
 * :connect:: Number of started SSL/TLS handshakes in client mode
 * :connect_good:: Number of established SSL/TLS sessions in client mode
 * :connect_renegotiate:: Number of start renegotiations in client mode
 * :timeouts:: Number of sessions proposed by clients that were found in the
 *             cache but had expired due to timeouts
 */
static VALUE
ossl_sslctx_get_session_cache_stats(VALUE self)
{
    SSL_CTX *ctx;
    VALUE hash;

    GetSSLCTX(self, ctx);

    hash = rb_hash_new();
    rb_hash_aset(hash, ID2SYM(rb_intern("cache_num")), LONG2NUM(SSL_CTX_sess_number(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("connect")), LONG2NUM(SSL_CTX_sess_connect(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("connect_good")), LONG2NUM(SSL_CTX_sess_connect_good(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("connect_renegotiate")), LONG2NUM(SSL_CTX_sess_connect_renegotiate(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("accept")), LONG2NUM(SSL_CTX_sess_accept(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("accept_good")), LONG2NUM(SSL_CTX_sess_accept_good(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("accept_renegotiate")), LONG2NUM(SSL_CTX_sess_accept_renegotiate(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("cache_hits")), LONG2NUM(SSL_CTX_sess_hits(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("cb_hits")), LONG2NUM(SSL_CTX_sess_cb_hits(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("cache_misses")), LONG2NUM(SSL_CTX_sess_misses(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("cache_full")), LONG2NUM(SSL_CTX_sess_cache_full(ctx)));
    rb_hash_aset(hash, ID2SYM(rb_intern("timeouts")), LONG2NUM(SSL_CTX_sess_timeouts(ctx)));

    return hash;
}


/*
 *  call-seq:
 *     ctx.flush_sessions(time) -> self
 *
 * Removes sessions in the internal cache that have expired at _time_.
 */
static VALUE
ossl_sslctx_flush_sessions(int argc, VALUE *argv, VALUE self)
{
    VALUE arg1;
    SSL_CTX *ctx;
    time_t tm = 0;

    rb_scan_args(argc, argv, "01", &arg1);

    GetSSLCTX(self, ctx);

    if (NIL_P(arg1)) {
        tm = time(0);
    } else if (rb_obj_is_instance_of(arg1, rb_cTime)) {
        tm = NUM2TIMET(rb_funcall(arg1, rb_intern("to_i"), 0));
    } else {
        ossl_raise(rb_eArgError, "arg must be Time or nil");
    }

#ifdef HAVE_SSL_CTX_FLUSH_SESSIONS_EX
    SSL_CTX_flush_sessions_ex(ctx, tm);
#else
    SSL_CTX_flush_sessions(ctx, (long)tm);
#endif

    return self;
}

/*
 * SSLSocket class
 */
static inline int
ssl_started(SSL *ssl)
{
    /* BIO is created through ossl_ssl_setup(), called by #connect or #accept */
    return SSL_get_rbio(ssl) != NULL;
}

static void
ossl_ssl_mark(void *ptr)
{
    SSL *ssl = ptr;
    rb_gc_mark_movable((VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx));
}

static void
ossl_ssl_free(void *ssl)
{
    SSL_free(ssl);
}

static void
ossl_ssl_compact(void *ptr)
{
    SSL *ssl = ptr;
    VALUE self = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    if (self) {
        (void)SSL_set_ex_data(ssl, ossl_ssl_ex_ptr_idx,
                              (void *)rb_gc_location(self));
    }
}

const rb_data_type_t ossl_ssl_type = {
    .wrap_struct_name = "OpenSSL/SSL",
    .function = {
        .dmark = ossl_ssl_mark,
        .dfree = ossl_ssl_free,
        .dcompact = ossl_ssl_compact,
    },
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED,
};

static VALUE
ossl_ssl_s_alloc(VALUE klass)
{
    return TypedData_Wrap_Struct(klass, &ossl_ssl_type, NULL);
}

/*
 * call-seq:
 *    SSLSocket.new(io) => aSSLSocket
 *    SSLSocket.new(io, ctx) => aSSLSocket
 *    SSLSocket.new(io, ctx, sync_close:) => aSSLSocket
 *
 * Creates a new SSL socket from the underlying socket _io_ and the SSLContext
 * _ctx_.
 *
 * _io_ is typically a TCPSocket or Socket from the socket library, but can be
 * any object that behaves like an IO object. See below for details.
 *
 * If _ctx_ is provided the SSL Sockets initial params will be taken from
 * the context.
 *
 * The optional _sync_close_ keyword parameter sets the _sync_close_ instance
 * variable. Setting this to +true+ will cause the underlying socket to be
 * closed when the SSL/TLS connection is shut down.
 *
 * The OpenSSL::Buffering module provides additional IO methods.
 *
 * This method will freeze the SSLContext if one is provided;
 * however, session management is still allowed in the frozen SSLContext.
 *
 * == Using an \IO-like object as the underlying socket
 *
 * As of version 4.1, _io_ must respond to at least the following methods,
 * which must behave in the same way as the methods of IO with the same name:
 *
 * - <tt>write_nonblock(string, exception: false)</tt>
 * - <tt>read_nonblock(maxlen, buffer, exception: false)</tt>
 * - <tt>wait_readable(timeout)</tt>
 * - <tt>wait_writable(timeout)</tt>
 * - <tt>close</tt>
 * - <tt>closed?</tt>
 *
 * Future versions may require _io_ to respond to more methods of IO.
 */
static VALUE
ossl_ssl_initialize(int argc, VALUE *argv, VALUE self)
{
    static ID kw_ids[1];
    VALUE kw_args[1];
    VALUE opts;

    VALUE io, v_ctx;
    SSL *ssl;
    SSL_CTX *ctx;

    argc = rb_scan_args(argc, argv, "11:", &io, &v_ctx, &opts);
    if (!kw_ids[0]) {
        kw_ids[0] = rb_intern_const("sync_close");
    }
    rb_get_kwargs(opts, kw_ids, 0, 1, kw_args);
    ossl_want_uninitialized(self, &ossl_ssl_type);

    if (argc == 1)
        v_ctx = rb_funcall(cSSLContext, rb_intern("new"), 0);
    if (kw_args[0] != Qundef) {
        rb_ivar_set(self, id_i_sync_close, kw_args[0]);
    }

    GetSSLCTX(v_ctx, ctx);
    rb_ivar_set(self, id_i_context, v_ctx);
    rb_ivar_set(self, id_original_context, v_ctx);
    ossl_sslctx_setup(v_ctx);

    rb_ivar_set(self, id_io, io);

    ssl = SSL_new(ctx);
    if (!ssl)
        ossl_raise(eSSLError, NULL);
    RTYPEDDATA_DATA(self) = ssl;

    if (!SSL_set_ex_data(ssl, ossl_ssl_ex_ptr_idx, (void *)self))
        ossl_raise(eSSLError, "SSL_set_ex_data");

    rb_call_super(0, NULL);

    return self;
}

/*
 * call-seq:
 *    ssl.io -> io
 *    ssl.to_io -> io
 *
 * Returns the underlying IO object.
 */
static VALUE
ossl_ssl_get_io(VALUE self)
{
    return rb_attr_get(self, id_io);
}

#ifndef HAVE_RB_IO_DESCRIPTOR
static int
io_descriptor_fallback(VALUE io)
{
    rb_io_t *fptr;
    GetOpenFile(io, fptr);
    return fptr->fd;
}
#define rb_io_descriptor io_descriptor_fallback
#endif

static BIO *ossl_ssl_bio_setup(SSL *ssl);

static VALUE
ossl_ssl_setup(VALUE self)
{
    VALUE io;
    SSL *ssl;

    GetSSL(self, ssl);
    if (ssl_started(ssl))
        return Qtrue;

    io = ossl_ssl_get_io(self);
    if (RB_TYPE_P(io, T_FILE)) {
        rb_io_t *fptr;
        GetOpenFile(io, fptr);
        rb_io_check_readable(fptr);
        rb_io_check_writable(fptr);
        rb_io_set_nonblock(fptr);
        if (!SSL_set_fd(ssl, TO_SOCKET(rb_io_descriptor(io))))
            ossl_raise(eSSLError, "SSL_set_fd");
    }
    else {
        rb_ivar_set(self, id_bio_rbuf, rb_str_buf_new(0));
        rb_ivar_set(self, id_bio_wbuf, rb_str_buf_new(0));

        BIO *bio = ossl_ssl_bio_setup(ssl);
        SSL_set_bio(ssl, bio, bio);
    }

    return Qtrue;
}

#ifndef HAVE_RB_IO_CLOSED_P
static VALUE
rb_io_closed_p(VALUE io)
{
    return RFILE(io)->fptr->fd < 0 ? Qtrue : Qfalse;
}
#endif

static void
ssl_unset_fd_if_closed(const SSL *ssl)
{
    VALUE self = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    VALUE io = ossl_ssl_get_io(self);

    if (!RB_TYPE_P(io, T_FILE))
        return;
    if (RTEST(rb_io_closed_p(io))) {
        BIO *bio = SSL_get_rbio(ssl);
        BIO_set_fd(bio, -1, BIO_NOCLOSE);
    }
}

static void
ssl_call_begin(VALUE self)
{
    VALUE io = ossl_ssl_get_io(self);
    if (RB_TYPE_P(io, T_FILE))
        (void)rb_io_descriptor(io);
    ossl_cb_state_begin();

    if (RB_FL_TEST(self, OSSL_FL_IN_USE))
        ossl_raise(eSSLError, "SSL call reentered");
    RB_FL_SET(self, OSSL_FL_IN_USE);
}

static int
ssl_call_end(VALUE self)
{
    int saved_errno, state;

#ifdef _WIN32
    saved_errno = rb_w32_map_errno(WSAGetLastError());
#else
    saved_errno = errno;
#endif

    RB_FL_UNSET(self, OSSL_FL_IN_USE);

    state = ossl_cb_state_end();
    if (state) {
        /* must cleanup OpenSSL error stack before re-raising */
        ossl_clear_error();
        rb_jump_tag(state);
    }

    return saved_errno;
}

static VALUE
peer_ip_address(VALUE io)
{
    VALUE remote_address = rb_funcall(io, rb_intern("remote_address"), 0);

    return rb_funcall(remote_address, rb_intern("inspect_sockaddr"), 0);
}

static VALUE
fallback_peer_ip_address(VALUE self, VALUE exc)
{
    return rb_str_new_cstr("(null)");
}

static VALUE
peeraddr_ip_str(VALUE self)
{
    VALUE io = ossl_ssl_get_io(self);
    return rb_rescue(peer_ip_address, io, fallback_peer_ip_address, Qnil);
}

static VALUE
ossl_start_ssl(VALUE self, int (*func)(SSL *), const char *funcname)
{
    SSL *ssl;

    GetSSL(self, ssl);

#ifdef __APPLE__
  retry:;
#endif
    ssl_call_begin(self);
    int ret = func(ssl);
    int saved_errno = ssl_call_end(self);

    int code = SSL_get_error(ssl, ret);
    switch (code) {
      case SSL_ERROR_NONE:
        return self;
      case SSL_ERROR_WANT_WRITE:
        return sym_wait_writable;
      case SSL_ERROR_WANT_READ:
        return sym_wait_readable;
      case SSL_ERROR_SYSCALL:
        if (saved_errno) {
            ossl_clear_error();
#ifdef __APPLE__
            /* See ossl_ssl_write_internal() */
            if (saved_errno == EPROTOTYPE)
                goto retry;
#endif
            rb_exc_raise(rb_syserr_new(saved_errno, funcname));
        }
        /* fallthrough */
      default: {
        VALUE str = rb_sprintf(
            "%s%s returned=%d errno=%d peeraddr=%"PRIsVALUE" state=%s",
            funcname,
            code == SSL_ERROR_SYSCALL ? " SYSCALL" : "",
            code,
            saved_errno,
            peeraddr_ip_str(self),
            SSL_state_string_long(ssl)
        );
#if defined(SSL_R_CERTIFICATE_VERIFY_FAILED)
        unsigned long err = ERR_peek_last_error();
        if (ERR_GET_LIB(err) == ERR_LIB_SSL &&
            ERR_GET_REASON(err) == SSL_R_CERTIFICATE_VERIFY_FAILED) {
            long verify_result = SSL_get_verify_result(ssl);
            const char *err_msg = ERR_reason_error_string(err),
                  *verify_msg = X509_verify_cert_error_string(verify_result);
            if (!err_msg)
                err_msg = "(null)";
            if (!verify_msg)
                verify_msg = "(null)";
            ossl_clear_error(); /* let ossl_raise() not append message */
            rb_str_catf(str, ": %s (%s)", err_msg, verify_msg);
        }
#endif
        rb_exc_raise(ossl_make_error(eSSLError, str));
      }
    }
}

/*
 * call-seq:
 *    ssl.ssl_connect -> self, :wait_readable, or :wait_writable
 */
static VALUE
ossl_ssl_connect(VALUE self)
{
    ossl_ssl_setup(self);
    return ossl_start_ssl(self, SSL_connect, "SSL_connect");
}

/*
 * call-seq:
 *    ssl.ssl_accept -> self, :wait_readable, or :wait_writable
 */
static VALUE
ossl_ssl_accept(VALUE self)
{
    ossl_ssl_setup(self);
    return ossl_start_ssl(self, SSL_accept, "SSL_accept");
}

/*
 * TODO: This shouldn't be necessary, but we do not want to use
 * String.new(capacity: len) in #sysread because it allocates Hash objects
 * for the kwargs.
 */
static VALUE
ossl_ssl_string_new_capacity(VALUE self, VALUE len)
{
    rb_len_t capa = NUM2LEN(len);
    return rb_str_buf_new(capa >= 0 ? capa : 0);
}

/*
 * call-seq:
 *    ssl.ssl_read(len, str) -> str, nil, :wait_readable, or :wait_writable
 */
static VALUE
ossl_ssl_read(VALUE self, VALUE len, VALUE str)
{
    SSL *ssl;
    int ilen;

    GetSSL(self, ssl);
    if (!ssl_started(ssl))
        rb_raise(eSSLError, "SSL session is not started yet");

    ilen = NUM2INT(len);
    if (ilen < 0)
        rb_raise(rb_eArgError, "negative length %d given", ilen);
    StringValue(str);
    if ((rb_len_t)rb_str_capacity(str) >= ilen)
        rb_str_modify(str);
    else
        rb_str_modify_expand(str, ilen - RSTRING_LEN(str));

    if (ilen == 0) {
        rb_str_set_len(str, 0);
        return str;
    }

    ssl_call_begin(self);
    rb_str_locktmp(str);
    int nread = SSL_read(ssl, RSTRING_PTR(str), ilen);
    rb_str_unlocktmp(str);
    int saved_errno = ssl_call_end(self);

    switch (SSL_get_error(ssl, nread)) {
      case SSL_ERROR_NONE:
        rb_str_set_len(str, nread);
        return str;
      case SSL_ERROR_ZERO_RETURN:
        return Qnil;
      case SSL_ERROR_WANT_WRITE:
        return sym_wait_writable;
      case SSL_ERROR_WANT_READ:
        return sym_wait_readable;
      case SSL_ERROR_SYSCALL:
        if (saved_errno) {
            ossl_clear_error();
            rb_exc_raise(rb_syserr_new(saved_errno, "SSL_read"));
        }
        if (!ERR_peek_error()) {
            /*
             * The underlying BIO returned 0. This is actually a
             * protocol error. But unfortunately, not all
             * implementations cleanly shutdown the TLS connection
             * but just shutdown/close the TCP connection. So report
             * EOF for now...
             */
            return Qnil;
        }
        /* fall through */
      default:
        ossl_raise(eSSLError, "SSL_read");
    }
}

/*
 * call-seq:
 *    ssl.ssl_write(str) -> integer, :wait_readable, or :wait_writable
 */
static VALUE
ossl_ssl_write(VALUE self, VALUE str)
{
    SSL *ssl;

    GetSSL(self, ssl);
    if (!ssl_started(ssl))
        rb_raise(eSSLError, "SSL session is not started yet");

    str = rb_obj_as_string(str);
    /* SSL_write(3ssl) manpage states num == 0 is undefined */
    int num = RSTRING_LENINT(str);
    if (num == 0)
        return INT2FIX(0);

#ifdef __APPLE__
  retry:;
#endif
    ssl_call_begin(self);
    int frozen = RB_OBJ_FROZEN(str);
    if (!frozen) {
        int state;
        rb_protect(rb_str_locktmp, str, &state);
        if (state) {
            ssl_call_end(self);
            rb_jump_tag(state);
        }
    }
    int nwritten = SSL_write(ssl, RSTRING_PTR(str), num);
    if (!frozen) {
        rb_str_unlocktmp(str);
    }
    int saved_errno = ssl_call_end(self);

    switch (SSL_get_error(ssl, nwritten)) {
      case SSL_ERROR_NONE:
        return INT2NUM(nwritten);
      case SSL_ERROR_WANT_WRITE:
        return sym_wait_writable;
      case SSL_ERROR_WANT_READ:
        return sym_wait_readable;
      case SSL_ERROR_SYSCALL:
        if (saved_errno) {
            ossl_clear_error();
#ifdef __APPLE__
            /*
             * It appears that send syscall can return EPROTOTYPE if the
             * socket is being torn down. Retry to get a proper errno to
             * make the error handling in line with the socket library.
             * [Bug #14713] https://bugs.ruby-lang.org/issues/14713
             */
            if (saved_errno == EPROTOTYPE)
                goto retry;
#endif
            rb_exc_raise(rb_syserr_new(saved_errno, "SSL_write"));
        }
        /* fallthrough */
      default:
        ossl_raise(eSSLError, "SSL_write");
    }
}

/*
 * call-seq:
 *    ssl.ssl_shutdown -> 0, 1, :wait_readable, or :wait_writable
 *
 * Calls SSL_shutdown() once. This is a low-level method used by #close and
 * #close_write.
 *
 * This method works in two steps. First, it sends a close_notify alert to the
 * peer and returns 0 or 1 on success. A return value of 0 indicates that the
 * alert has been sent, but not received, and a return value of 1 indicates
 * that the alert has been sent and received.
 *
 * When called again, it attempts to receive a close_notify alert from the peer
 * and returns 1 on success.
 *
 * This method does not block. If the underlying socket is not ready,
 * +:wait_readable+ or +:wait_writable+ is returned. If an unrecoverable error
 * occurs, SSLError or SystemCallError is raised.
 *
 * Most users should use this method only to send the alert. The peer's alert
 * can be received by reading from the socket until it reaches EOF.
 *
 * See also the man page SSL_shutdown(3).
 */
static VALUE
ossl_ssl_shutdown(VALUE self)
{
    SSL *ssl;
    int ret, saved_errno;

    GetSSL(self, ssl);
    if (!ssl_started(ssl))
        rb_raise(eSSLError, "SSL session is not started yet");

    ssl_call_begin(self);
    ret = SSL_shutdown(ssl);
    saved_errno = ssl_call_end(self);

    if (ret >= 0)
        return INT2FIX(ret);

    switch (SSL_get_error(ssl, ret)) {
      case SSL_ERROR_WANT_WRITE:
        return sym_wait_writable;
      case SSL_ERROR_WANT_READ:
        return sym_wait_readable;
      case SSL_ERROR_SYSCALL:
        if (saved_errno) {
            ossl_clear_error();
            rb_exc_raise(rb_syserr_new(saved_errno, "SSL_shutdown"));
        }
        /* fallthrough */
      default:
        ossl_raise(eSSLError, "SSL_shutdown");
    }
}

/*
 * call-seq:
 *    ssl.cert => cert or nil
 *
 * The X509 certificate for this socket endpoint.
 */
static VALUE
ossl_ssl_get_cert(VALUE self)
{
    SSL *ssl;
    X509 *cert = NULL;

    GetSSL(self, ssl);

    /*
     * Is this OpenSSL bug? Should add a ref?
     * TODO: Ask for.
     */
    cert = SSL_get_certificate(ssl); /* NO DUPs => DON'T FREE. */

    if (!cert) {
        return Qnil;
    }
    return ossl_x509_new(cert);
}

/*
 * call-seq:
 *    ssl.peer_cert => cert or nil
 *
 * The X509 certificate for this socket's peer.
 */
static VALUE
ossl_ssl_get_peer_cert(VALUE self)
{
    SSL *ssl;
    X509 *cert = NULL;
    VALUE obj;

    GetSSL(self, ssl);

    cert = SSL_get_peer_certificate(ssl); /* Adds a ref => Safe to FREE. */

    if (!cert) {
        return Qnil;
    }
    obj = ossl_x509_new(cert);
    X509_free(cert);

    return obj;
}

/*
 * call-seq:
 *    ssl.peer_cert_chain => [cert, ...] or nil
 *
 * The X509 certificate chain for this socket's peer.
 */
static VALUE
ossl_ssl_get_peer_cert_chain(VALUE self)
{
    SSL *ssl;
    STACK_OF(X509) *chain;
    X509 *cert;
    VALUE ary;
    int i, num;

    GetSSL(self, ssl);

    chain = SSL_get_peer_cert_chain(ssl);
    if(!chain) return Qnil;
    num = sk_X509_num(chain);
    ary = rb_ary_new2(num);
    for (i = 0; i < num; i++){
        cert = sk_X509_value(chain, i);
        rb_ary_push(ary, ossl_x509_new(cert));
    }

    return ary;
}

/*
 * call-seq:
 *    ssl.ssl_version => String
 *
 * Returns a String representing the SSL/TLS version that was negotiated
 * for the connection, for example "TLSv1.2".
 */
static VALUE
ossl_ssl_get_version(VALUE self)
{
    SSL *ssl;

    GetSSL(self, ssl);

    return rb_str_new2(SSL_get_version(ssl));
}

/*
 * call-seq:
 *    ssl.cipher -> nil or [name, version, bits, alg_bits]
 *
 * Returns the cipher suite actually used in the current session, or nil if
 * no session has been established.
 */
static VALUE
ossl_ssl_get_cipher(VALUE self)
{
    SSL *ssl;
    const SSL_CIPHER *cipher;

    GetSSL(self, ssl);
    cipher = SSL_get_current_cipher(ssl);
    return cipher ? ossl_ssl_cipher_to_ary(cipher) : Qnil;
}

/*
 * call-seq:
 *    ssl.state => string
 *
 * A description of the current connection state. This is for diagnostic
 * purposes only.
 */
static VALUE
ossl_ssl_get_state(VALUE self)
{
    SSL *ssl;
    VALUE ret;

    GetSSL(self, ssl);

    ret = rb_str_new2(SSL_state_string(ssl));
    if (ruby_verbose) {
        rb_str_cat2(ret, ": ");
        rb_str_cat2(ret, SSL_state_string_long(ssl));
    }
    return ret;
}

/*
 * call-seq:
 *    ssl.pending => Integer
 *
 * Returns the number of bytes buffered by the OpenSSL library and immediately
 * available for reading with #sysread.
 *
 * This does not include data read ahead and buffered by SSLSocket. It may
 * therefore return 0 even when data is available for reading with methods
 * that are aware of the SSLSocket buffer, such as #read or #gets.
 *
 * See also the man page SSL_pending(3).
 */
static VALUE
ossl_ssl_pending(VALUE self)
{
    SSL *ssl;

    GetSSL(self, ssl);

    return INT2NUM(SSL_pending(ssl));
}

/*
 * call-seq:
 *    ssl.session_reused? -> true | false
 *
 * Returns +true+ if a reused session was negotiated during the handshake.
 */
static VALUE
ossl_ssl_session_reused(VALUE self)
{
    SSL *ssl;

    GetSSL(self, ssl);

    return SSL_session_reused(ssl) ? Qtrue : Qfalse;
}

/*
 * call-seq:
 *    ssl.session = session -> session
 *
 * Sets the Session to be used when the connection is established.
 */
static VALUE
ossl_ssl_set_session(VALUE self, VALUE arg1)
{
    SSL *ssl;
    SSL_SESSION *sess;

    GetSSL(self, ssl);
    GetSSLSession(arg1, sess);

    if (SSL_set_session(ssl, sess) != 1)
        ossl_raise(eSSLError, "SSL_set_session");

    return arg1;
}

/*
 * call-seq:
 *    ssl.hostname = hostname -> hostname
 *
 * Sets the server hostname used for SNI. This needs to be set before
 * SSLSocket#connect.
 */
static VALUE
ossl_ssl_set_hostname(VALUE self, VALUE arg)
{
    SSL *ssl;
    char *hostname = NULL;

    GetSSL(self, ssl);

    if (!NIL_P(arg))
        hostname = StringValueCStr(arg);

    if (!SSL_set_tlsext_host_name(ssl, hostname))
        ossl_raise(eSSLError, NULL);

    /* for SSLSocket#hostname */
    rb_ivar_set(self, id_i_hostname, arg);

    return arg;
}

/*
 * call-seq:
 *    ssl.verify_result => Integer
 *
 * Returns the result of the peer certificates verification.  See verify(1)
 * for error values and descriptions.
 *
 * If no peer certificate was presented X509_V_OK is returned.
 */
static VALUE
ossl_ssl_get_verify_result(VALUE self)
{
    SSL *ssl;

    GetSSL(self, ssl);

    return LONG2NUM(SSL_get_verify_result(ssl));
}

/*
 * call-seq:
 *    ssl.finished_message -> string or nil
 *
 * Returns the contents of the last +Finished+ message sent to the peer.
 */
static VALUE
ossl_ssl_get_finished(VALUE self)
{
    SSL *ssl;
    char sizer[1];
    size_t len;

    GetSSL(self, ssl);

    len = SSL_get_finished(ssl, sizer, 0);
    if (len == 0)
        return Qnil;

    VALUE str = rb_str_new(NULL, len);
    SSL_get_finished(ssl, RSTRING_PTR(str), len);
    return str;
}

/*
 * call-seq:
 *    ssl.peer_finished_message -> string or nil
 *
 * Returns the contents of the last +Finished+ message expected to be sent
 * by the peer.
 */
static VALUE
ossl_ssl_get_peer_finished(VALUE self)
{
    SSL *ssl;
    char sizer[1];
    size_t len;

    GetSSL(self, ssl);

    len = SSL_get_peer_finished(ssl, sizer, 0);
    if (len == 0)
        return Qnil;

    VALUE str = rb_str_new(NULL, len);
    SSL_get_peer_finished(ssl, RSTRING_PTR(str), len);
    return str;
}

/*
 * call-seq:
 *    ssl.client_ca => [x509name, ...] or nil
 *
 * Returns the list of client CAs. Please note that in contrast to
 * SSLContext#client_ca= no array of X509::Certificate is returned but
 * X509::Name instances of the CA's subject distinguished name.
 *
 * In server mode, returns the list set by SSLContext#client_ca=.
 * In client mode, returns the list of client CAs sent from the server.
 */
static VALUE
ossl_ssl_get_client_ca_list(VALUE self)
{
    SSL *ssl;
    STACK_OF(X509_NAME) *ca;

    GetSSL(self, ssl);

    ca = SSL_get_client_CA_list(ssl);
    if (!ca)
        return Qnil;
    return ossl_x509name_sk2ary(ca);
}

# ifdef OSSL_USE_NEXTPROTONEG
/*
 * call-seq:
 *    ssl.npn_protocol => String | nil
 *
 * Returns the protocol string that was finally selected by the client
 * during the handshake.
 */
static VALUE
ossl_ssl_npn_protocol(VALUE self)
{
    SSL *ssl;
    const unsigned char *out;
    unsigned int outlen;

    GetSSL(self, ssl);

    SSL_get0_next_proto_negotiated(ssl, &out, &outlen);
    if (!outlen)
        return Qnil;
    else
        return rb_str_new((const char *) out, outlen);
}
# endif

/*
 * call-seq:
 *    ssl.alpn_protocol => String | nil
 *
 * Returns the ALPN protocol string that was finally selected by the server
 * during the handshake.
 */
static VALUE
ossl_ssl_alpn_protocol(VALUE self)
{
    SSL *ssl;
    const unsigned char *out;
    unsigned int outlen;

    GetSSL(self, ssl);

    SSL_get0_alpn_selected(ssl, &out, &outlen);
    if (!outlen)
        return Qnil;
    else
        return rb_str_new((const char *) out, outlen);
}

/*
 * call-seq:
 *    session.export_keying_material(label, length) -> String
 *
 * Enables use of shared session key material in accordance with RFC 5705.
 */
static VALUE
ossl_ssl_export_keying_material(int argc, VALUE *argv, VALUE self)
{
    SSL *ssl;
    VALUE str;
    VALUE label;
    VALUE length;
    VALUE context;
    unsigned char *p;
    size_t len;
    int use_ctx = 0;
    unsigned char *ctx = NULL;
    size_t ctx_len = 0;
    int ret;

    rb_scan_args(argc, argv, "21", &label, &length, &context);
    StringValue(label);

    GetSSL(self, ssl);

    len = (size_t)NUM2LEN(length);
    str = rb_str_new(0, len);
    p = (unsigned char *)RSTRING_PTR(str);
    if (!NIL_P(context)) {
        use_ctx = 1;
        StringValue(context);
        ctx = (unsigned char *)RSTRING_PTR(context);
        ctx_len = RSTRING_LEN(context);
    }
    ret = SSL_export_keying_material(ssl, p, len, (char *)RSTRING_PTR(label),
                                     RSTRING_LENINT(label), ctx, ctx_len, use_ctx);
    if (ret == 0 || ret == -1) {
        ossl_raise(eSSLError, "SSL_export_keying_material");
    }
    return str;
}

/*
 * call-seq:
 *    ssl.tmp_key => PKey or nil
 *
 * Returns the ephemeral key used in case of forward secrecy cipher.
 */
static VALUE
ossl_ssl_tmp_key(VALUE self)
{
    SSL *ssl;
    EVP_PKEY *key;

    GetSSL(self, ssl);
    if (!SSL_get_server_tmp_key(ssl, &key))
        return Qnil;
    return ossl_pkey_wrap(key);
}

#ifdef HAVE_SSL_GET0_PEER_SIGNATURE_NAME
/*
 * call-seq:
 *    ssl.sigalg => String or nil
 *
 * Returns the signature algorithm name, the IANA name of the signature scheme
 * used by the local to sign the TLS handshake.
 */
static VALUE
ossl_ssl_get_sigalg(VALUE self)
{
    SSL *ssl;
    const char *name;

    GetSSL(self, ssl);
    if (!SSL_get0_signature_name(ssl, &name))
        return Qnil;
    return rb_str_new_cstr(name);
}

/*
 * call-seq:
 *    ssl.peer_sigalg => String or nil
 *
 * Returns the signature algorithm name, the IANA name of the signature scheme
 * used by the peer to sign the TLS handshake.
 */
static VALUE
ossl_ssl_get_peer_sigalg(VALUE self)
{
    SSL *ssl;
    const char *name;

    GetSSL(self, ssl);
    if (!SSL_get0_peer_signature_name(ssl, &name))
        return Qnil;
    return rb_str_new_cstr(name);
}
#endif

#ifdef HAVE_SSL_GET0_GROUP_NAME
/*
 * call-seq:
 *    ssl.group => String or nil
 *
 * Returns the name of the group that was used for the key agreement of the
 * current TLS session establishment.
 */
static VALUE
ossl_ssl_get_group(VALUE self)
{
    SSL *ssl;
    const char *name;

    GetSSL(self, ssl);
    if (!(name = SSL_get0_group_name(ssl)))
        return Qnil;
    return rb_str_new_cstr(name);
}
#endif

#ifdef OSSL_USE_DTLS
/*
 * call-seq:
 *    ssl.mtu = integer
 *
 * Sets the MTU for the connection. Handshake messages are sent in datagrams of
 * at most this size in bytes, not including the IP and UDP headers.
 * OpenSSL::SSL::OP_NO_QUERY_MTU must also be set in SSLContext#options, or
 * \OpenSSL discards the value when the handshake starts.
 *
 * See also the man page SSL_set_mtu(3).
 */
static VALUE
ossl_ssl_set_mtu(VALUE self, VALUE v)
{
    SSL *ssl;
    long mtu;

    GetSSL(self, ssl);
    mtu = NUM2LONG(v);

    if (!SSL_set_mtu(ssl, mtu))
        ossl_raise(eSSLError, "SSL_set_mtu");
    return v;
}

/*
 * call-seq:
 *    ssl.event_timeout -> Float or nil
 *
 * Returns the number of seconds after which #handle_events should be called,
 * or +nil+ if no timer is running.
 *
 * See also the man page SSL_get_event_timeout(3).
 */
static VALUE
ossl_ssl_get_event_timeout(VALUE self)
{
    SSL *ssl;
    struct timeval tv;
    int is_infinite;

    GetSSL(self, ssl);
    if (!SSL_get_event_timeout(ssl, &tv, &is_infinite))
        ossl_raise(eSSLError, "SSL_get_event_timeout");
    if (is_infinite)
        return Qnil;
    return DBL2NUM((double)tv.tv_sec + (double)tv.tv_usec / 1000000.0);
}

/*
 * call-seq:
 *    ssl.handle_events -> nil
 *
 * Calls SSL_handle_events() once. If the timer reported by #event_timeout
 * has expired, the messages that the peer has not answered are sent again.
 *
 * This method does not block. SSLError is raised if SSL_handle_events()
 * fails, for example when the peer has not answered after a number of
 * retransmissions.
 *
 * See also the man page SSL_handle_events(3).
 */
static VALUE
ossl_ssl_handle_events(VALUE self)
{
    SSL *ssl;
    int ret;

    GetSSL(self, ssl);
    ssl_call_begin(self);
    ret = SSL_handle_events(ssl);
    ssl_call_end(self);
    if (!ret)
        ossl_raise(eSSLError, "SSL_handle_events");
    return Qnil;
}

# ifdef OSSL_USE_SRTP
/*
 * call-seq:
 *    ssl.srtp_profile -> String or nil
 *
 * Returns the name of the SRTP protection profile that was selected during
 * the handshake, or +nil+ if no profile was selected.
 *
 * See also the man page SSL_get_selected_srtp_profile(3).
 */
static VALUE
ossl_ssl_get_srtp_profile(VALUE self)
{
    SSL *ssl;
    const SRTP_PROTECTION_PROFILE *profile;

    GetSSL(self, ssl);
    if (!(profile = SSL_get_selected_srtp_profile(ssl)))
        return Qnil;
    return rb_str_new_cstr(profile->name);
}
# endif
#endif /* OSSL_USE_DTLS */

/*
 * ossl_ssl_bio_meth
 */
static BIO *
ossl_ssl_bio_setup(SSL *ssl)
{
    BIO *bio = BIO_new(ossl_ssl_bio_meth);
    if (!bio)
        ossl_raise(eOSSLError, "BIO_new");

    BIO_set_data(bio, ssl);
    BIO_set_init(bio, 1);
    return bio;
}

struct bio_call_args {
    int state_orig;
    VALUE (*func)(VALUE);
    VALUE args;
};

static VALUE
bio_call_jump(VALUE args_)
{
    struct bio_call_args *args = (void *)args_;
    rb_jump_tag(args->state_orig);
}

static VALUE
bio_call_rescue(VALUE args_, VALUE exc)
{
    struct bio_call_args *args = (void *)args_;
    return args->func(args->args);
}

static VALUE
bio_call_pending(VALUE args_)
{
    return rb_rescue(bio_call_jump, args_, bio_call_rescue, args_);
}

/*
 * BIO functions may be called by OpenSSL when something has already gone
 * wrong, such as when a Ruby callback registered to SSLContext raised an
 * exception or was interrupted by Thread#kill.
 *
 * Here, we execute func(args) when a jump is already pending, but only if it
 * is an ordinary StandardError, because we don't want to swallow a fatal like
 * Thread#kill.
 */
static int
bio_call(VALUE (*func)(VALUE), VALUE args)
{
    struct ossl_err_state es;
    int state, state_orig = ossl_cb_state_get();

    ossl_err_state_save(&es);
    if (!state_orig) {
        rb_protect(func, args, &state);
        if (state)
            ossl_cb_state_set(state);
    }
    else {
        struct bio_call_args pargs = { state_orig, func, args };
        ossl_cb_state_end();
        ossl_cb_state_begin();
        rb_protect(bio_call_pending, (VALUE)&pargs, &state);
        ossl_cb_state_set(state ? state : state_orig);
    }
    ossl_err_state_restore(&es);

    errno = 0;
#ifdef _WIN32
    WSASetLastError(0);
#endif
    return !state;
}

struct bwrite_args {
    BIO *bio;
    const char *data;
    int dlen;
    int ret;
};

static VALUE
bio_bwrite0(VALUE args_)
{
    struct bwrite_args *args = (void *)args_;
    SSL *ssl;
    VALUE self, io, buf, fargs[2], ret;

    ssl = BIO_get_data(args->bio);
    self = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    io = ossl_ssl_get_io(self);

    buf = rb_attr_get(self, id_bio_wbuf);
    if ((rb_len_t)rb_str_capacity(buf) >= args->dlen)
        rb_str_modify(buf);
    else
        rb_str_modify_expand(buf, args->dlen - RSTRING_LEN(buf));
    memcpy(RSTRING_PTR(buf), args->data, args->dlen);
    rb_str_set_len(buf, args->dlen);

    fargs[0] = buf;
    fargs[1] = nonblock_kwargs;
    ret = rb_funcallv_kw(io, id_write_nonblock, 2, fargs, RB_PASS_KEYWORDS);

    if (RB_INTEGER_TYPE_P(ret)) {
        int len = NUM2INT(ret);
        if (len < 0 || len > args->dlen)
            rb_raise(rb_eTypeError, "write_nonblock wrote too much data");
        args->ret = len;
    }
    else if (ret == sym_wait_readable) {
        BIO_set_retry_read(args->bio);
        args->ret = -1;
    }
    else if (ret == sym_wait_writable) {
        BIO_set_retry_write(args->bio);
        args->ret = -1;
    }
    else {
        rb_raise(rb_eTypeError, "write_nonblock must return an Integer, "
                 ":wait_readable, or :wait_writable");
    }
    return Qnil;
}

static int
bio_bwrite(BIO *bio, const char *data, int dlen)
{
    struct bwrite_args args = { bio, data, dlen, -1 };
    BIO_clear_retry_flags(bio);
    if (bio_call(bio_bwrite0, (VALUE)&args))
        return args.ret;
    return -1;
}

struct bread_args {
    BIO *bio;
    char *data;
    int dlen;
    int ret;
};

static VALUE
bio_bread0(VALUE args_)
{
    struct bread_args *args = (void *)args_;
    SSL *ssl;
    VALUE self, io, fargs[3], ret;

    ssl = BIO_get_data(args->bio);
    self = (VALUE)SSL_get_ex_data(ssl, ossl_ssl_ex_ptr_idx);
    io = ossl_ssl_get_io(self);

    fargs[0] = INT2NUM(args->dlen);
    fargs[1] = rb_attr_get(self, id_bio_rbuf);
    fargs[2] = nonblock_kwargs;
    ret = rb_funcallv_kw(io, id_read_nonblock, 3, fargs, RB_PASS_KEYWORDS);

    if (RB_TYPE_P(ret, T_STRING)) {
        int len = RSTRING_LENINT(ret);
        if (len > args->dlen)
            rb_raise(rb_eTypeError, "read_nonblock returned too much data");
        memcpy(args->data, RSTRING_PTR(ret), len);
        args->ret = len;
    }
    else if (NIL_P(ret)) {
#if (OSSL_OPENSSL_PREREQ(3, 0, 0) && !OSSL_OPENSSL_PREREQ(4, 0, 0)) || defined(OPENSSL_IS_AWSLC)
        /*
         * Only needed for OpenSSL 3.x and AWS-LC. OpenSSL 4.x will
         * automatically handle it based on the return value of 0 in the BIO
         * layer.
         *
         * OpenSSL 1.1.1 and LibreSSL don't use BIO_eof().
         */
        BIO_set_flags(args->bio, BIO_FLAGS_IN_EOF);
#endif
        args->ret = 0;
    }
    else if (ret == sym_wait_readable) {
        BIO_set_retry_read(args->bio);
        args->ret = -1;
    }
    else if (ret == sym_wait_writable) {
        BIO_set_retry_write(args->bio);
        args->ret = -1;
    }
    else {
        rb_raise(rb_eTypeError, "read_nonblock must return a String, nil, "
                 ":wait_readable, or :wait_writable");
    }
    return Qnil;
}

static int
bio_bread(BIO *bio, char *data, int dlen)
{
    struct bread_args args = { bio, data, dlen, -1 };
    BIO_clear_retry_flags(bio);
    if (bio_call(bio_bread0, (VALUE)&args))
        return args.ret;
    return -1;
}

static long
bio_ctrl(BIO *bio, int cmd, long larg, void *parg)
{
    switch (cmd) {
#if (OSSL_OPENSSL_PREREQ(3, 0, 0) && !OSSL_OPENSSL_PREREQ(4, 0, 0)) || defined(OPENSSL_IS_AWSLC)
      case BIO_CTRL_EOF:
        return BIO_test_flags(bio, BIO_FLAGS_IN_EOF) != 0;
#endif
      case BIO_CTRL_FLUSH:
        return 1;
      default:
        return 0;
    }
}

#endif /* !defined(OPENSSL_NO_SOCK) */

void
Init_ossl_ssl(void)
{
#if 0
    rb_mWaitReadable = rb_define_module_under(rb_cIO, "WaitReadable");
    rb_mWaitWritable = rb_define_module_under(rb_cIO, "WaitWritable");
#endif

#ifndef OPENSSL_NO_SOCK
    ossl_ssl_ex_ptr_idx = SSL_get_ex_new_index(0, (void *)"ossl_ssl_ex_ptr_idx", 0, 0, 0);
    if (ossl_ssl_ex_ptr_idx < 0)
        ossl_raise(rb_eRuntimeError, "SSL_get_ex_new_index");
    ossl_sslctx_ex_ptr_idx = SSL_CTX_get_ex_new_index(0, (void *)"ossl_sslctx_ex_ptr_idx", 0, 0, 0);
    if (ossl_sslctx_ex_ptr_idx < 0)
        ossl_raise(rb_eRuntimeError, "SSL_CTX_get_ex_new_index");

    /* Document-module: OpenSSL::SSL
     *
     * Use SSLContext to set up the parameters for a TLS (former SSL)
     * connection. Both client and server TLS connections are supported.
     * SSLSocket may be used in conjunction with a TCPServer and an instance
     * of SSLContext to set up connections.
     */
    mSSL = rb_define_module_under(mOSSL, "SSL");

    /* Document-class: OpenSSL::SSL::SSLError
     *
     * Generic error class raised by SSLSocket and SSLContext.
     */
    eSSLError = rb_define_class_under(mSSL, "SSLError", eOSSLError);
    eSSLErrorWaitReadable = rb_define_class_under(mSSL, "SSLErrorWaitReadable", eSSLError);
    rb_include_module(eSSLErrorWaitReadable, rb_mWaitReadable);
    eSSLErrorWaitWritable = rb_define_class_under(mSSL, "SSLErrorWaitWritable", eSSLError);
    rb_include_module(eSSLErrorWaitWritable, rb_mWaitWritable);

    Init_ossl_ssl_session();

    /* Document-class: OpenSSL::SSL::SSLContext
     *
     * An SSLContext is used to set various options regarding certificates,
     * algorithms, verification, session caching, etc.  The SSLContext is
     * used to create an SSLSocket.
     *
     * All attributes must be set before creating an SSLSocket as the
     * SSLContext will be frozen afterward.
     */
    cSSLContext = rb_define_class_under(mSSL, "SSLContext", rb_cObject);
    rb_define_alloc_func(cSSLContext, ossl_sslctx_s_alloc);
    rb_undef_method(cSSLContext, "initialize_copy");
#ifdef OSSL_USE_DTLS
    rb_define_singleton_method(cSSLContext, "dtls", ossl_sslctx_s_dtls, 0);
#endif

    /*
     * Context certificate
     *
     * The _cert_, _key_, and _extra_chain_cert_ attributes are deprecated.
     * It is recommended to use #add_certificate instead.
     */
    rb_attr(cSSLContext, rb_intern_const("cert"), 1, 1, Qfalse);

    /*
     * Context private key
     *
     * The _cert_, _key_, and _extra_chain_cert_ attributes are deprecated.
     * It is recommended to use #add_certificate instead.
     */
    rb_attr(cSSLContext, rb_intern_const("key"), 1, 1, Qfalse);

    /*
     * A certificate or Array of certificates that will be sent to the client.
     */
    rb_attr(cSSLContext, rb_intern_const("client_ca"), 1, 1, Qfalse);

    /*
     * The path to a file containing PEM-format CA certificates.
     *
     * This attribute is mutually exclusive with #cert_store. See also
     * OpenSSL::X509::Store#add_file.
     *
     * Setting both is deprecated and will be rejected in a future version of
     * Ruby/OpenSSL. Currently, the certificates are added to the supplied
     * cert_store object.
     */
    rb_attr(cSSLContext, rb_intern_const("ca_file"), 1, 1, Qfalse);

    /*
     * The path to a directory containing CA certificates in PEM format.
     *
     * Files are looked up by subject's X509 name's hash value.
     *
     * This attribute is mutually exclusive with #cert_store. See also
     * OpenSSL::X509::Store#add_path.
     *
     * Setting both is deprecated and will be rejected in a future version of
     * Ruby/OpenSSL. Currently, the certificates are added to the supplied
     * cert_store object.
     */
    rb_attr(cSSLContext, rb_intern_const("ca_path"), 1, 1, Qfalse);

    /*
     * Maximum session lifetime in seconds.
     */
    rb_attr(cSSLContext, rb_intern_const("timeout"), 1, 1, Qfalse);

    /*
     * Session verification mode.
     *
     * Valid modes are VERIFY_NONE, VERIFY_PEER, VERIFY_CLIENT_ONCE,
     * VERIFY_FAIL_IF_NO_PEER_CERT and defined on OpenSSL::SSL
     *
     * The default mode is VERIFY_NONE, which does not perform any verification
     * at all.
     *
     * See SSL_CTX_set_verify(3) for details.
     */
    rb_attr(cSSLContext, rb_intern_const("verify_mode"), 1, 1, Qfalse);

    /*
     * Number of CA certificates to walk when verifying a certificate chain.
     */
    rb_attr(cSSLContext, rb_intern_const("verify_depth"), 1, 1, Qfalse);

    /*
     * A callback for additional certificate verification.  The callback is
     * invoked for each certificate in the chain.
     *
     * The callback is invoked with two values.  _preverify_ok_ indicates
     * indicates if the verification was passed (+true+) or not (+false+).
     * _store_context_ is an OpenSSL::X509::StoreContext containing the
     * context used for certificate verification.
     *
     * If the callback returns +false+, the chain verification is immediately
     * stopped and a bad_certificate alert is then sent.
     */
    rb_attr(cSSLContext, rb_intern_const("verify_callback"), 1, 1, Qfalse);

    /*
     * Whether to check the server certificate is valid for the hostname.
     *
     * In order to make this work, verify_mode must be set to VERIFY_PEER and
     * the server hostname must be given by OpenSSL::SSL::SSLSocket#hostname=.
     */
    rb_attr(cSSLContext, rb_intern_const("verify_hostname"), 1, 1, Qfalse);

    /*
     * An OpenSSL::X509::Store used for certificate verification.
     */
    rb_attr(cSSLContext, rb_intern_const("cert_store"), 1, 1, Qfalse);

    /*
     * An Array of extra X509 certificates to be added to the certificate
     * chain.
     *
     * The _cert_, _key_, and _extra_chain_cert_ attributes are deprecated.
     * It is recommended to use #add_certificate instead.
     */
    rb_attr(cSSLContext, rb_intern_const("extra_chain_cert"), 1, 1, Qfalse);

    /*
     * A callback invoked when a client certificate is requested by a server
     * and no certificate has been set (see #add_certificate).
     *
     * The callback is invoked with the SSLSocket, and must return a
     * two-element Array of an OpenSSL::X509::Certificate and the corresponding
     * private key OpenSSL::PKey::PKey, or nil to send no certificate.
     */
    rb_attr(cSSLContext, rb_intern_const("client_cert_cb"), 1, 1, Qfalse);

#ifndef OPENSSL_NO_DH
    /*
     * A callback invoked when DH parameters are required for ephemeral DH key
     * exchange.
     *
     * The callback is invoked with the SSLSocket, a
     * flag indicating the use of an export cipher and the keylength
     * required.
     *
     * The callback must return an OpenSSL::PKey::DH instance of the correct
     * key length.
     *
     * <b>Deprecated in version 3.0.</b> Use #tmp_dh= instead.
     */
    rb_attr(cSSLContext, rb_intern_const("tmp_dh_callback"), 1, 1, Qfalse);
#endif

    /*
     * Sets the context in which a session can be reused.  This allows
     * sessions for multiple applications to be distinguished, for example, by
     * name.
     */
    rb_attr(cSSLContext, rb_intern_const("session_id_context"), 1, 1, Qfalse);

    /*
     * A callback invoked on a server when a session is proposed by the client
     * but the session could not be found in the server's internal cache.
     *
     * The callback is invoked with the SSLSocket and session id.  The
     * callback may return a Session from an external cache.
     */
    rb_attr(cSSLContext, rb_intern_const("session_get_cb"), 1, 1, Qfalse);

    /*
     * A callback invoked when a new session was negotiated.
     *
     * The callback is invoked with an SSLSocket.  If +false+ is returned the
     * session will be removed from the internal cache.
     */
    rb_attr(cSSLContext, rb_intern_const("session_new_cb"), 1, 1, Qfalse);

    /*
     * A callback invoked when a session is removed from the internal cache.
     *
     * The callback is invoked with an SSLContext and a Session.
     *
     * IMPORTANT NOTE: It is currently not possible to use this safely in a
     * multi-threaded application. The callback is called inside a global lock
     * and it can randomly cause deadlock on Ruby thread switching.
     */
    rb_attr(cSSLContext, rb_intern_const("session_remove_cb"), 1, 1, Qfalse);

    /*
     * A callback invoked whenever a new handshake is initiated on an
     * established connection. May be used to disable renegotiation entirely.
     *
     * The callback is invoked with the active SSLSocket. The callback's
     * return value is ignored. A normal return indicates "approval" of the
     * renegotiation and will continue the process. To forbid renegotiation
     * and to cancel the process, raise an exception within the callback.
     *
     * === Disable client renegotiation
     *
     * When running a server, it is often desirable to disable client
     * renegotiation entirely. You may use a callback as follows to implement
     * this feature:
     *
     *   ctx.renegotiation_cb = lambda do |ssl|
     *     raise RuntimeError, "Client renegotiation disabled"
     *   end
     */
    rb_attr(cSSLContext, rb_intern_const("renegotiation_cb"), 1, 1, Qfalse);
#ifdef OSSL_USE_NEXTPROTONEG
    /*
     * An Enumerable of Strings. Each String represents a protocol to be
     * advertised as the list of supported protocols for Next Protocol
     * Negotiation. Supported in OpenSSL 1.0.1 and higher. Has no effect
     * on the client side. If not set explicitly, the NPN extension will
     * not be sent by the server in the handshake.
     *
     * === Example
     *
     *   ctx.npn_protocols = ["http/1.1", "spdy/2"]
     */
    rb_attr(cSSLContext, rb_intern_const("npn_protocols"), 1, 1, Qfalse);
    /*
     * A callback invoked on the client side when the client needs to select
     * a protocol from the list sent by the server. Supported in OpenSSL 1.0.1
     * and higher. The client MUST select a protocol of those advertised by
     * the server. If none is acceptable, raising an error in the callback
     * will cause the handshake to fail. Not setting this callback explicitly
     * means not supporting the NPN extension on the client - any protocols
     * advertised by the server will be ignored.
     *
     * === Example
     *
     *   ctx.npn_select_cb = lambda do |protocols|
     *     # inspect the protocols and select one
     *     protocols.first
     *   end
     */
    rb_attr(cSSLContext, rb_intern_const("npn_select_cb"), 1, 1, Qfalse);
#endif

    /*
     * An Enumerable of Strings. Each String represents a protocol to be
     * advertised as the list of supported protocols for Application-Layer
     * Protocol Negotiation. Supported in OpenSSL 1.0.2 and higher. Has no
     * effect on the server side. If not set explicitly, the ALPN extension will
     * not be included in the handshake.
     *
     * === Example
     *
     *   ctx.alpn_protocols = ["http/1.1", "spdy/2", "h2"]
     */
    rb_attr(cSSLContext, rb_intern_const("alpn_protocols"), 1, 1, Qfalse);
    /*
     * A callback invoked on the server side when the server needs to select
     * a protocol from the list sent by the client. Supported in OpenSSL 1.0.2
     * and higher. The callback must return a protocol of those advertised by
     * the client. If none is acceptable, raising an error in the callback
     * will cause the handshake to fail. Not setting this callback explicitly
     * means not supporting the ALPN extension on the server - any protocols
     * advertised by the client will be ignored.
     *
     * === Example
     *
     *   ctx.alpn_select_cb = lambda do |protocols|
     *     # inspect the protocols and select one
     *     protocols.first
     *   end
     */
    rb_attr(cSSLContext, rb_intern_const("alpn_select_cb"), 1, 1, Qfalse);

    /*
     * A callback invoked when TLS key material is generated or received, in
     * order to allow applications to store this keying material for debugging
     * purposes.
     *
     * The callback is invoked with an SSLSocket and a string containing the
     * key material in the format used by NSS for its SSLKEYLOGFILE debugging
     * output.
     *
     * It is only compatible with OpenSSL >= 1.1.1. Even if LibreSSL implements
     * SSL_CTX_set_keylog_callback() from v3.4.2, it does nothing (see
     * https://github.com/libressl-portable/openbsd/commit/648d39f0f035835d0653342d139883b9661e9cb6).
     *
     * === Example
     *
     *   context.keylog_cb = proc do |_sock, line|
     *     File.open('ssl_keylog_file', "a") do |f|
     *       f.write("#{line}\n")
     *     end
     *   end
     */
    rb_attr(cSSLContext, rb_intern_const("keylog_cb"), 1, 1, Qfalse);

    rb_define_alias(cSSLContext, "ssl_timeout", "timeout");
    rb_define_alias(cSSLContext, "ssl_timeout=", "timeout=");
    rb_define_method(cSSLContext, "min_version=", ossl_sslctx_set_min_version, 1);
    rb_define_method(cSSLContext, "max_version=", ossl_sslctx_set_max_version, 1);
    rb_define_method(cSSLContext, "ciphers",     ossl_sslctx_get_ciphers, 0);
    rb_define_method(cSSLContext, "ciphers=",    ossl_sslctx_set_ciphers, 1);
    rb_define_method(cSSLContext, "ciphersuites=", ossl_sslctx_set_ciphersuites, 1);
#ifdef HAVE_SSL_CTX_SET1_SIGALGS_LIST // Not in LibreSSL yet
    rb_define_method(cSSLContext, "sigalgs=", ossl_sslctx_set_sigalgs, 1);
#endif
#ifdef HAVE_SSL_CTX_SET1_CLIENT_SIGALGS_LIST // Not in LibreSSL or AWS-LC yet
    rb_define_method(cSSLContext, "client_sigalgs=", ossl_sslctx_set_client_sigalgs, 1);
#endif
#ifndef OPENSSL_NO_DH
    rb_define_method(cSSLContext, "tmp_dh=", ossl_sslctx_set_tmp_dh, 1);
#endif
    rb_define_method(cSSLContext, "groups=", ossl_sslctx_set_groups, 1);
    rb_define_alias(cSSLContext, "ecdh_curves=", "groups=");
#ifdef OSSL_USE_SRTP
    rb_define_method(cSSLContext, "srtp_profiles=", ossl_sslctx_set_srtp_profiles, 1);
#endif
    rb_define_method(cSSLContext, "security_level", ossl_sslctx_get_security_level, 0);
    rb_define_method(cSSLContext, "security_level=", ossl_sslctx_set_security_level, 1);
#ifdef SSL_MODE_SEND_FALLBACK_SCSV
    rb_define_method(cSSLContext, "enable_fallback_scsv", ossl_sslctx_enable_fallback_scsv, 0);
#endif
    rb_define_method(cSSLContext, "add_certificate", ossl_sslctx_add_certificate, -1);

    rb_define_method(cSSLContext, "setup", ossl_sslctx_setup, 0);
    rb_define_alias(cSSLContext, "freeze", "setup");

    /*
     * No session caching for client or server
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_OFF", LONG2NUM(SSL_SESS_CACHE_OFF));

    /*
     * Client sessions are added to the session cache
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_CLIENT", LONG2NUM(SSL_SESS_CACHE_CLIENT)); /* doesn't actually do anything in 0.9.8e */

    /*
     * Server sessions are added to the session cache
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_SERVER", LONG2NUM(SSL_SESS_CACHE_SERVER));

    /*
     * Both client and server sessions are added to the session cache
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_BOTH", LONG2NUM(SSL_SESS_CACHE_BOTH)); /* no different than CACHE_SERVER in 0.9.8e */

    /*
     * Normally the session cache is checked for expired sessions every 255
     * connections.  Since this may lead to a delay that cannot be controlled,
     * the automatic flushing may be disabled and #flush_sessions can be
     * called explicitly.
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_NO_AUTO_CLEAR", LONG2NUM(SSL_SESS_CACHE_NO_AUTO_CLEAR));

    /*
     * Always perform external lookups of sessions even if they are in the
     * internal cache.
     *
     * This flag has no effect on clients
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_NO_INTERNAL_LOOKUP", LONG2NUM(SSL_SESS_CACHE_NO_INTERNAL_LOOKUP));

    /*
     * Never automatically store sessions in the internal store.
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_NO_INTERNAL_STORE", LONG2NUM(SSL_SESS_CACHE_NO_INTERNAL_STORE));

    /*
     * Enables both SESSION_CACHE_NO_INTERNAL_LOOKUP and
     * SESSION_CACHE_NO_INTERNAL_STORE.
     */
    rb_define_const(cSSLContext, "SESSION_CACHE_NO_INTERNAL", LONG2NUM(SSL_SESS_CACHE_NO_INTERNAL));

    rb_define_method(cSSLContext, "session_add",     ossl_sslctx_session_add, 1);
    rb_define_method(cSSLContext, "session_remove",     ossl_sslctx_session_remove, 1);
    rb_define_method(cSSLContext, "session_cache_mode",     ossl_sslctx_get_session_cache_mode, 0);
    rb_define_method(cSSLContext, "session_cache_mode=",     ossl_sslctx_set_session_cache_mode, 1);
    rb_define_method(cSSLContext, "session_cache_size",     ossl_sslctx_get_session_cache_size, 0);
    rb_define_method(cSSLContext, "session_cache_size=",     ossl_sslctx_set_session_cache_size, 1);
    rb_define_method(cSSLContext, "session_cache_stats",     ossl_sslctx_get_session_cache_stats, 0);
    rb_define_method(cSSLContext, "flush_sessions",     ossl_sslctx_flush_sessions, -1);
    rb_define_method(cSSLContext, "options",     ossl_sslctx_get_options, 0);
    rb_define_method(cSSLContext, "options=",     ossl_sslctx_set_options, 1);

    /*
     * Document-class: OpenSSL::SSL::SSLSocket
     */
    cSSLSocket = rb_define_class_under(mSSL, "SSLSocket", rb_cObject);
    rb_define_alloc_func(cSSLSocket, ossl_ssl_s_alloc);
    rb_define_method(cSSLSocket, "initialize", ossl_ssl_initialize, -1);
    rb_undef_method(cSSLSocket, "initialize_copy");
    rb_define_method(cSSLSocket, "io", ossl_ssl_get_io, 0);
    rb_define_alias(cSSLSocket, "to_io", "io");
    rb_define_private_method(cSSLSocket, "ssl_connect", ossl_ssl_connect, 0);
    rb_define_private_method(cSSLSocket, "ssl_accept", ossl_ssl_accept, 0);
    rb_define_private_method(cSSLSocket, "string_new_capacity", ossl_ssl_string_new_capacity, 1);
    rb_define_private_method(cSSLSocket, "ssl_read", ossl_ssl_read, 2);
    rb_define_private_method(cSSLSocket, "ssl_write", ossl_ssl_write, 1);
    rb_define_method(cSSLSocket, "ssl_shutdown", ossl_ssl_shutdown, 0);
    rb_define_method(cSSLSocket, "cert",       ossl_ssl_get_cert, 0);
    rb_define_method(cSSLSocket, "peer_cert",  ossl_ssl_get_peer_cert, 0);
    rb_define_method(cSSLSocket, "peer_cert_chain", ossl_ssl_get_peer_cert_chain, 0);
    rb_define_method(cSSLSocket, "ssl_version",    ossl_ssl_get_version, 0);
    rb_define_method(cSSLSocket, "cipher",     ossl_ssl_get_cipher, 0);
    rb_define_method(cSSLSocket, "state",      ossl_ssl_get_state, 0);
    rb_define_method(cSSLSocket, "pending",    ossl_ssl_pending, 0);
    rb_define_method(cSSLSocket, "session_reused?",    ossl_ssl_session_reused, 0);
    /* implementation of OpenSSL::SSL::SSLSocket#session is in lib/openssl/ssl.rb */
    rb_define_method(cSSLSocket, "session=",    ossl_ssl_set_session, 1);
    rb_define_method(cSSLSocket, "verify_result", ossl_ssl_get_verify_result, 0);
    rb_define_method(cSSLSocket, "client_ca", ossl_ssl_get_client_ca_list, 0);
    /* #hostname is defined in lib/openssl/ssl.rb */
    rb_define_method(cSSLSocket, "hostname=", ossl_ssl_set_hostname, 1);
    rb_define_method(cSSLSocket, "min_version=", ossl_ssl_set_min_version, 1);
    rb_define_method(cSSLSocket, "max_version=", ossl_ssl_set_max_version, 1);
    rb_define_method(cSSLSocket, "add_certificate", ossl_ssl_add_certificate, -1);
    rb_define_method(cSSLSocket, "finished_message", ossl_ssl_get_finished, 0);
    rb_define_method(cSSLSocket, "peer_finished_message", ossl_ssl_get_peer_finished, 0);
    rb_define_method(cSSLSocket, "tmp_key", ossl_ssl_tmp_key, 0);
    rb_define_method(cSSLSocket, "alpn_protocol", ossl_ssl_alpn_protocol, 0);
    rb_define_method(cSSLSocket, "export_keying_material", ossl_ssl_export_keying_material, -1);
# ifdef OSSL_USE_NEXTPROTONEG
    rb_define_method(cSSLSocket, "npn_protocol", ossl_ssl_npn_protocol, 0);
# endif
#ifdef HAVE_SSL_GET0_PEER_SIGNATURE_NAME
    rb_define_method(cSSLSocket, "sigalg", ossl_ssl_get_sigalg, 0);
    rb_define_method(cSSLSocket, "peer_sigalg", ossl_ssl_get_peer_sigalg, 0);
#endif
#ifdef HAVE_SSL_GET0_GROUP_NAME
    rb_define_method(cSSLSocket, "group", ossl_ssl_get_group, 0);
#endif

#ifdef OSSL_USE_DTLS
    /*
     * Document-class: OpenSSL::SSL::DTLSSocket
     *
     * An SSLSocket for DTLS. A DTLSSocket is the connection with one peer,
     * and uses a context from SSLContext.dtls, which DTLSSocket.new creates
     * if none is given. The underlying socket, typically a UDPSocket, must
     * be connected to the peer, also for #accept.
     *
     *   ctx = OpenSSL::SSL::SSLContext.dtls
     *   udp = UDPSocket.new
     *   udp.connect("192.0.2.1", 4433)
     *   ssl = OpenSSL::SSL::DTLSSocket.new(udp, ctx)
     *   ssl.connect
     *   ssl.syswrite("ping")
     *   ssl.sysread(2048) #=> "pong"
     *
     * DTLSSocket and SSLContext.dtls require \OpenSSL 3.2 or later with DTLS
     * enabled.
     *
     * == Retransmission
     *
     * The blocking methods call #handle_events while they wait for the
     * underlying socket. A program that uses the non-blocking methods must
     * call #handle_events when #event_timeout seconds have passed, also
     * after the handshake:
     *
     *   loop do
     *     case ssl.connect_nonblock(exception: false)
     *     when :wait_readable
     *       udp.wait_readable(ssl.event_timeout)
     *     when :wait_writable
     *       udp.wait_writable(ssl.event_timeout)
     *     else
     *       break
     *     end
     *     ssl.handle_events
     *   end
     *
     * With DTLS 1.3, read from the DTLSSocket regularly even when no data is
     * expected: the peer's acknowledgments and NewSessionTicket messages are
     * only processed while reading.
     */
    cDTLSSocket = rb_define_class_under(mSSL, "DTLSSocket", cSSLSocket);
    rb_define_method(cDTLSSocket, "mtu=", ossl_ssl_set_mtu, 1);
    rb_define_method(cDTLSSocket, "event_timeout", ossl_ssl_get_event_timeout, 0);
    rb_define_method(cDTLSSocket, "handle_events", ossl_ssl_handle_events, 0);
# ifdef OSSL_USE_SRTP
    rb_define_method(cDTLSSocket, "srtp_profile", ossl_ssl_get_srtp_profile, 0);
# endif
#endif /* OSSL_USE_DTLS */

    rb_define_const(mSSL, "VERIFY_NONE", INT2NUM(SSL_VERIFY_NONE));
    rb_define_const(mSSL, "VERIFY_PEER", INT2NUM(SSL_VERIFY_PEER));
    rb_define_const(mSSL, "VERIFY_FAIL_IF_NO_PEER_CERT", INT2NUM(SSL_VERIFY_FAIL_IF_NO_PEER_CERT));
    rb_define_const(mSSL, "VERIFY_CLIENT_ONCE", INT2NUM(SSL_VERIFY_CLIENT_ONCE));

    rb_define_const(mSSL, "OP_ALL", UINT64T2NUM(SSL_OP_ALL));
#ifdef SSL_OP_NO_EXTENDED_MASTER_SECRET /* OpenSSL 3.0 */
    rb_define_const(mSSL, "OP_NO_EXTENDED_MASTER_SECRET", UINT64T2NUM(SSL_OP_NO_EXTENDED_MASTER_SECRET));
#endif
#ifdef SSL_OP_CLEANSE_PLAINTEXT /* OpenSSL 3.0 */
    rb_define_const(mSSL, "OP_CLEANSE_PLAINTEXT", UINT64T2NUM(SSL_OP_CLEANSE_PLAINTEXT));
#endif
    rb_define_const(mSSL, "OP_LEGACY_SERVER_CONNECT", UINT64T2NUM(SSL_OP_LEGACY_SERVER_CONNECT));
#ifdef SSL_OP_ENABLE_KTLS /* OpenSSL 3.0 */
    rb_define_const(mSSL, "OP_ENABLE_KTLS", UINT64T2NUM(SSL_OP_ENABLE_KTLS));
#endif
    rb_define_const(mSSL, "OP_TLSEXT_PADDING", UINT64T2NUM(SSL_OP_TLSEXT_PADDING));
    rb_define_const(mSSL, "OP_SAFARI_ECDHE_ECDSA_BUG", UINT64T2NUM(SSL_OP_SAFARI_ECDHE_ECDSA_BUG));
#ifdef SSL_OP_IGNORE_UNEXPECTED_EOF /* OpenSSL 3.0 */
    rb_define_const(mSSL, "OP_IGNORE_UNEXPECTED_EOF", UINT64T2NUM(SSL_OP_IGNORE_UNEXPECTED_EOF));
#endif
#ifdef SSL_OP_ALLOW_CLIENT_RENEGOTIATION /* OpenSSL 3.0 */
    rb_define_const(mSSL, "OP_ALLOW_CLIENT_RENEGOTIATION", UINT64T2NUM(SSL_OP_ALLOW_CLIENT_RENEGOTIATION));
#endif
#ifdef SSL_OP_DISABLE_TLSEXT_CA_NAMES /* OpenSSL 3.0 */
    rb_define_const(mSSL, "OP_DISABLE_TLSEXT_CA_NAMES", UINT64T2NUM(SSL_OP_DISABLE_TLSEXT_CA_NAMES));
#endif
#ifdef SSL_OP_ALLOW_NO_DHE_KEX /* OpenSSL 1.1.1, missing in LibreSSL */
    rb_define_const(mSSL, "OP_ALLOW_NO_DHE_KEX", UINT64T2NUM(SSL_OP_ALLOW_NO_DHE_KEX));
#endif
    rb_define_const(mSSL, "OP_DONT_INSERT_EMPTY_FRAGMENTS", UINT64T2NUM(SSL_OP_DONT_INSERT_EMPTY_FRAGMENTS));
    rb_define_const(mSSL, "OP_NO_TICKET", UINT64T2NUM(SSL_OP_NO_TICKET));
    rb_define_const(mSSL, "OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION", UINT64T2NUM(SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION));
    rb_define_const(mSSL, "OP_NO_COMPRESSION", UINT64T2NUM(SSL_OP_NO_COMPRESSION));
    rb_define_const(mSSL, "OP_ALLOW_UNSAFE_LEGACY_RENEGOTIATION", UINT64T2NUM(SSL_OP_ALLOW_UNSAFE_LEGACY_RENEGOTIATION));
#ifdef SSL_OP_NO_ENCRYPT_THEN_MAC /* OpenSSL 1.1.1, missing in LibreSSL */
    rb_define_const(mSSL, "OP_NO_ENCRYPT_THEN_MAC", UINT64T2NUM(SSL_OP_NO_ENCRYPT_THEN_MAC));
#endif
#ifdef SSL_OP_ENABLE_MIDDLEBOX_COMPAT /* OpenSSL 1.1.1, missing in LibreSSL */
    rb_define_const(mSSL, "OP_ENABLE_MIDDLEBOX_COMPAT", UINT64T2NUM(SSL_OP_ENABLE_MIDDLEBOX_COMPAT));
#endif
#ifdef SSL_OP_PRIORITIZE_CHACHA /* OpenSSL 1.1.1, missing in LibreSSL */
    rb_define_const(mSSL, "OP_PRIORITIZE_CHACHA", UINT64T2NUM(SSL_OP_PRIORITIZE_CHACHA));
#endif
#ifdef SSL_OP_NO_ANTI_REPLAY /* OpenSSL 1.1.1, missing in LibreSSL */
    rb_define_const(mSSL, "OP_NO_ANTI_REPLAY", UINT64T2NUM(SSL_OP_NO_ANTI_REPLAY));
#endif
    rb_define_const(mSSL, "OP_NO_SSLv3", UINT64T2NUM(SSL_OP_NO_SSLv3));
    rb_define_const(mSSL, "OP_NO_TLSv1", UINT64T2NUM(SSL_OP_NO_TLSv1));
    rb_define_const(mSSL, "OP_NO_TLSv1_1", UINT64T2NUM(SSL_OP_NO_TLSv1_1));
    rb_define_const(mSSL, "OP_NO_TLSv1_2", UINT64T2NUM(SSL_OP_NO_TLSv1_2));
    rb_define_const(mSSL, "OP_NO_TLSv1_3", UINT64T2NUM(SSL_OP_NO_TLSv1_3));
    rb_define_const(mSSL, "OP_CIPHER_SERVER_PREFERENCE", UINT64T2NUM(SSL_OP_CIPHER_SERVER_PREFERENCE));
    rb_define_const(mSSL, "OP_TLS_ROLLBACK_BUG", UINT64T2NUM(SSL_OP_TLS_ROLLBACK_BUG));
#ifdef SSL_OP_NO_RENEGOTIATION /* OpenSSL 1.1.1 and LibreSSL 4.1.1 */
    rb_define_const(mSSL, "OP_NO_RENEGOTIATION", UINT64T2NUM(SSL_OP_NO_RENEGOTIATION));
#endif
    rb_define_const(mSSL, "OP_CRYPTOPRO_TLSEXT_BUG", UINT64T2NUM(SSL_OP_CRYPTOPRO_TLSEXT_BUG));
#ifdef SSL_OP_NO_TX_CERTIFICATE_COMPRESSION /* OpenSSL 3.2 */
    rb_define_const(mSSL, "OP_NO_TX_CERTIFICATE_COMPRESSION", UINT64T2NUM(SSL_OP_NO_TX_CERTIFICATE_COMPRESSION));
#endif
#ifdef SSL_OP_NO_RX_CERTIFICATE_COMPRESSION /* OpenSSL 3.2 */
    rb_define_const(mSSL, "OP_NO_RX_CERTIFICATE_COMPRESSION", UINT64T2NUM(SSL_OP_NO_RX_CERTIFICATE_COMPRESSION));
#endif
#ifdef SSL_OP_ENABLE_KTLS_TX_ZEROCOPY_SENDFILE /* OpenSSL 3.2 */
    rb_define_const(mSSL, "OP_ENABLE_KTLS_TX_ZEROCOPY_SENDFILE", UINT64T2NUM(SSL_OP_ENABLE_KTLS_TX_ZEROCOPY_SENDFILE));
#endif
#ifdef SSL_OP_PREFER_NO_DHE_KEX /* OpenSSL 3.3 */
    rb_define_const(mSSL, "OP_PREFER_NO_DHE_KEX", UINT64T2NUM(SSL_OP_PREFER_NO_DHE_KEX));
#endif
#ifdef SSL_OP_LEGACY_EC_POINT_FORMATS /* OpenSSL 3.6 */
    rb_define_const(mSSL, "OP_LEGACY_EC_POINT_FORMATS", UINT64T2NUM(SSL_OP_LEGACY_EC_POINT_FORMATS));
#endif
#ifdef SSL_OP_ECH_GREASE /* OpenSSL 4.0 */
    rb_define_const(mSSL, "OP_ECH_GREASE", UINT64T2NUM(SSL_OP_ECH_GREASE));
#endif
#ifdef SSL_OP_ECH_TRIALDECRYPT /* OpenSSL 4.0 */
    rb_define_const(mSSL, "OP_ECH_TRIALDECRYPT", UINT64T2NUM(SSL_OP_ECH_TRIALDECRYPT));
#endif
#ifdef SSL_OP_ECH_IGNORE_CID /* OpenSSL 4.0 */
    rb_define_const(mSSL, "OP_ECH_IGNORE_CID", UINT64T2NUM(SSL_OP_ECH_IGNORE_CID));
#endif
#ifdef SSL_OP_ECH_GREASE_RETRY_CONFIG /* OpenSSL 4.0 */
    rb_define_const(mSSL, "OP_ECH_GREASE_RETRY_CONFIG", UINT64T2NUM(SSL_OP_ECH_GREASE_RETRY_CONFIG));
#endif

    /* SSL_OP_* flags for DTLS */
    rb_define_const(mSSL, "OP_NO_QUERY_MTU", UINT64T2NUM(SSL_OP_NO_QUERY_MTU));
#ifdef SSL_OP_COOKIE_EXCHANGE /* missing in AWS-LC */
    rb_define_const(mSSL, "OP_COOKIE_EXCHANGE", UINT64T2NUM(SSL_OP_COOKIE_EXCHANGE));
#endif
#ifdef SSL_OP_CISCO_ANYCONNECT /* missing in AWS-LC */
    rb_define_const(mSSL, "OP_CISCO_ANYCONNECT", UINT64T2NUM(SSL_OP_CISCO_ANYCONNECT));
#endif

    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_MICROSOFT_SESS_ID_BUG", UINT64T2NUM(SSL_OP_MICROSOFT_SESS_ID_BUG));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_NETSCAPE_CHALLENGE_BUG", UINT64T2NUM(SSL_OP_NETSCAPE_CHALLENGE_BUG));
    /* Deprecated in OpenSSL 0.9.8q and 1.0.0c. */
    rb_define_const(mSSL, "OP_NETSCAPE_REUSE_CIPHER_CHANGE_BUG", UINT64T2NUM(SSL_OP_NETSCAPE_REUSE_CIPHER_CHANGE_BUG));
    /* Deprecated in OpenSSL 1.0.1h and 1.0.2. */
    rb_define_const(mSSL, "OP_SSLREF2_REUSE_CERT_TYPE_BUG", UINT64T2NUM(SSL_OP_SSLREF2_REUSE_CERT_TYPE_BUG));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_MICROSOFT_BIG_SSLV3_BUFFER", UINT64T2NUM(SSL_OP_MICROSOFT_BIG_SSLV3_BUFFER));
    /* Deprecated in OpenSSL 0.9.7h and 0.9.8b. */
    rb_define_const(mSSL, "OP_MSIE_SSLV2_RSA_PADDING", UINT64T2NUM(SSL_OP_MSIE_SSLV2_RSA_PADDING));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_SSLEAY_080_CLIENT_DH_BUG", UINT64T2NUM(SSL_OP_SSLEAY_080_CLIENT_DH_BUG));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_TLS_D5_BUG", UINT64T2NUM(SSL_OP_TLS_D5_BUG));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_TLS_BLOCK_PADDING_BUG", UINT64T2NUM(SSL_OP_TLS_BLOCK_PADDING_BUG));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_SINGLE_ECDH_USE", UINT64T2NUM(SSL_OP_SINGLE_ECDH_USE));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_SINGLE_DH_USE", UINT64T2NUM(SSL_OP_SINGLE_DH_USE));
    /* Deprecated in OpenSSL 1.0.1k and 1.0.2. */
    rb_define_const(mSSL, "OP_EPHEMERAL_RSA", UINT64T2NUM(SSL_OP_EPHEMERAL_RSA));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_NO_SSLv2", UINT64T2NUM(SSL_OP_NO_SSLv2));
    /* Deprecated in OpenSSL 1.0.1. */
    rb_define_const(mSSL, "OP_PKCS1_CHECK_1", UINT64T2NUM(SSL_OP_PKCS1_CHECK_1));
    /* Deprecated in OpenSSL 1.0.1. */
    rb_define_const(mSSL, "OP_PKCS1_CHECK_2", UINT64T2NUM(SSL_OP_PKCS1_CHECK_2));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_NETSCAPE_CA_DN_BUG", UINT64T2NUM(SSL_OP_NETSCAPE_CA_DN_BUG));
    /* Deprecated in OpenSSL 1.1.0. */
    rb_define_const(mSSL, "OP_NETSCAPE_DEMO_CIPHER_CHANGE_BUG", UINT64T2NUM(SSL_OP_NETSCAPE_DEMO_CIPHER_CHANGE_BUG));


    /*
     * SSL/TLS version constants. Used by SSLContext#min_version= and
     * #max_version=
     */
    /* SSL 2.0 */
    rb_define_const(mSSL, "SSL2_VERSION", INT2NUM(SSL2_VERSION));
    /* SSL 3.0 */
    rb_define_const(mSSL, "SSL3_VERSION", INT2NUM(SSL3_VERSION));
    /* TLS 1.0 */
    rb_define_const(mSSL, "TLS1_VERSION", INT2NUM(TLS1_VERSION));
    /* TLS 1.1 */
    rb_define_const(mSSL, "TLS1_1_VERSION", INT2NUM(TLS1_1_VERSION));
    /* TLS 1.2 */
    rb_define_const(mSSL, "TLS1_2_VERSION", INT2NUM(TLS1_2_VERSION));
    /* TLS 1.3 */
    rb_define_const(mSSL, "TLS1_3_VERSION", INT2NUM(TLS1_3_VERSION));
    /* DTLS 1.0 */
    rb_define_const(mSSL, "DTLS1_VERSION", INT2NUM(DTLS1_VERSION));
    /* DTLS 1.2 */
    rb_define_const(mSSL, "DTLS1_2_VERSION", INT2NUM(DTLS1_2_VERSION));
#ifdef DTLS1_3_VERSION /* OpenSSL 4.1 */
    /* DTLS 1.3 */
    rb_define_const(mSSL, "DTLS1_3_VERSION", INT2NUM(DTLS1_3_VERSION));
#endif

    sym_wait_readable = ID2SYM(rb_intern_const("wait_readable"));
    sym_wait_writable = ID2SYM(rb_intern_const("wait_writable"));

    id_call = rb_intern_const("call");
    id_npn_protocols_encoded = rb_intern_const("npn_protocols_encoded");
    id_each = rb_intern_const("each");
    id_original_context = rb_intern_const("original_context");
    id_io = rb_intern_const("io");
    id_read_nonblock = rb_intern_const("read_nonblock");
    id_write_nonblock = rb_intern_const("write_nonblock");
    id_bio_rbuf = rb_intern_const("bio_rbuf");
    id_bio_wbuf = rb_intern_const("bio_wbuf");

#define DefIVarID(name) do \
    id_i_##name = rb_intern_const("@"#name); while (0)

    DefIVarID(cert_store);
    DefIVarID(ca_file);
    DefIVarID(ca_path);
    DefIVarID(verify_mode);
    DefIVarID(verify_depth);
    DefIVarID(verify_callback);
    DefIVarID(client_ca);
    DefIVarID(renegotiation_cb);
    DefIVarID(cert);
    DefIVarID(key);
    DefIVarID(extra_chain_cert);
    DefIVarID(client_cert_cb);
    DefIVarID(timeout);
    DefIVarID(session_id_context);
    DefIVarID(session_get_cb);
    DefIVarID(session_new_cb);
    DefIVarID(session_remove_cb);
    DefIVarID(npn_select_cb);
    DefIVarID(npn_protocols);
    DefIVarID(alpn_protocols);
    DefIVarID(alpn_select_cb);
    DefIVarID(servername_cb);
    DefIVarID(verify_hostname);
    DefIVarID(keylog_cb);
    DefIVarID(tmp_dh_callback);

    DefIVarID(context);
    DefIVarID(hostname);
    DefIVarID(sync_close);

    int bio_index = BIO_get_new_index();
    if (bio_index < 0)
        rb_raise(rb_eRuntimeError, "BIO_get_new_index");
    ossl_ssl_bio_meth = BIO_meth_new(BIO_TYPE_SOURCE_SINK | bio_index,
                                     "Ruby IO-like object");
    if (!ossl_ssl_bio_meth)
        rb_raise(rb_eRuntimeError, "BIO_meth_new");
    if (!BIO_meth_set_write(ossl_ssl_bio_meth, bio_bwrite) ||
        !BIO_meth_set_read(ossl_ssl_bio_meth, bio_bread) ||
        !BIO_meth_set_ctrl(ossl_ssl_bio_meth, bio_ctrl)) {
        BIO_meth_free(ossl_ssl_bio_meth);
        ossl_ssl_bio_meth = NULL;
        rb_raise(rb_eRuntimeError, "BIO_meth_set_*");
    }

    nonblock_kwargs = rb_hash_new();
    rb_hash_aset(nonblock_kwargs, ID2SYM(rb_intern_const("exception")), Qfalse);
    rb_obj_freeze(nonblock_kwargs);
    rb_global_variable(&nonblock_kwargs);
#endif /* !defined(OPENSSL_NO_SOCK) */
}
