#include <ruby.h>
#include <winioctl.h>

static VALUE
set_reparse_point(VALUE self, VALUE path, VALUE data)
{
    HANDLE f;
    WCHAR *wpath;
    DWORD ret, e = 0;

    FilePathValue(path);
    StringValue(data);
    wpath = rb_w32_mbstr_to_wstr(CP_UTF8, StringValueCStr(path), -1, NULL);
    if (!wpath) rb_memerror();
    f = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        e = GetLastError();
    }
    else {
        if (!DeviceIoControl(f, FSCTL_SET_REPARSE_POINT, RSTRING_PTR(data), RSTRING_LENINT(data),
                             NULL, 0, &ret, NULL)) {
            e = GetLastError();
        }
        CloseHandle(f);
    }
    free(wpath);
    if (e) rb_syserr_fail_str(rb_w32_map_errno(e), path);
    return Qnil;
}

void
Init_reparse_point(void)
{
    VALUE m = rb_define_module_under(rb_define_module("Bug"), "Win32");
    rb_define_module_function(m, "set_reparse_point", set_reparse_point, 2);
}
