#ifndef RUBY_WIN32_FILE_H
#define RUBY_WIN32_FILE_H

#ifndef IO_REPARSE_TAG_AF_UNIX
# define IO_REPARSE_TAG_AF_UNIX 0x80000023
#endif

enum {
    MINIMUM_REPARSE_BUFFER_PATH_LEN = 100
};
/* License: Ruby's */
typedef struct {
    ULONG  ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    union {
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            ULONG  Flags;
            WCHAR  PathBuffer[MINIMUM_REPARSE_BUFFER_PATH_LEN];
        } SymbolicLinkReparseBuffer;
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            WCHAR  PathBuffer[MINIMUM_REPARSE_BUFFER_PATH_LEN];
        } MountPointReparseBuffer;
    };
} rb_w32_reparse_buffer_t;

#define rb_w32_reparse_buffer_size(n) \
    (sizeof(rb_w32_reparse_buffer_t) + \
     ((n) > MINIMUM_REPARSE_BUFFER_PATH_LEN ? \
      sizeof(WCHAR)*((n)-MINIMUM_REPARSE_BUFFER_PATH_LEN) : 0))

int rb_w32_read_reparse_point(const WCHAR *path, rb_w32_reparse_buffer_t *rp,
                              size_t bufsize, WCHAR **result, DWORD *len);

int lchown(const char *path, int owner, int group);
int rb_w32_ulchown(const char *path, int owner, int group);
int rb_w32_uunlink_recursive(const char *path, bool multi_fs);
int fchmod(int fd, int mode);
#define HAVE_FCHMOD 0

UINT rb_w32_filecp(void);
WCHAR *rb_w32_home_dir(void);
VALUE rb_w32_getcwdofdrv(int drv);

rb_pid_t rb_w32_uspawn_process(int mode, const char *prog, char *const *argv,
                               int in_fd, int out_fd, int err_fd, DWORD flags);

#endif	/* RUBY_WIN32_FILE_H */
