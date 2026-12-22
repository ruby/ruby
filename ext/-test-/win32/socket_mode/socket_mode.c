#include <ruby.h>
#include <ruby/io.h>

static VALUE
set_nonblocking(VALUE self, VALUE io, VALUE nonblock)
{
    u_long arg = RTEST(nonblock);
    if (ioctlsocket(rb_io_descriptor(io), FIONBIO, &arg)) rb_sys_fail("ioctlsocket");
    return nonblock;
}

/* The socket must have no data to read. */
static VALUE
nonblocking_p(VALUE self, VALUE io)
{
    int fd = rb_io_descriptor(io);
    DWORD timeout = 100, len, flags = MSG_PEEK;
    char c;
    WSABUF buf = {1, &c};
    int r, e;

    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof(timeout));
    /* not recv, which follows the mode Ruby has recorded */
    r = WSARecv(rb_w32_get_osfhandle(fd), &buf, 1, &len, &flags, NULL, NULL);
    e = WSAGetLastError();
    timeout = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof(timeout));
    if (r != SOCKET_ERROR) rb_raise(rb_eRuntimeError, "data to read");
    switch (e) {
      case WSAEWOULDBLOCK: return Qtrue;
      case WSAETIMEDOUT: return Qfalse;
      default: rb_raise(rb_eRuntimeError, "WSARecv: %d", e);
    }
}

void
Init_socket_mode(void)
{
    VALUE m = rb_define_module_under(rb_define_module("Bug"), "Win32");
    rb_define_module_function(m, "set_nonblocking", set_nonblocking, 2);
    rb_define_module_function(m, "nonblocking?", nonblocking_p, 1);
}
