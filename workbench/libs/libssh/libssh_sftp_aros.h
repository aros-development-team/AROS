#ifndef LIBSSH_SFTP_AROS_H
#define LIBSSH_SFTP_AROS_H

#include <libssh/sftp.h>

int aros_sftp_fsetstat(int fd, int directory, const struct sftp_attributes_struct *attr);
int aros_sftp_close(int fd, int restore_time);

#endif
