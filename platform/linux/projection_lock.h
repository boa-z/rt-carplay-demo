#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static const char default_state_directory[] = "/var/lib/carplay";

static inline int lock_directory(const char *directory)
{
    struct stat properties;
    if (directory[0] != '/')
    {
        errno = EINVAL;
        return -1;
    }
    if ((mkdir(directory, 0700) < 0 && errno != EEXIST) || lstat(directory, &properties) < 0)
        return -1;
    if (!S_ISDIR(properties.st_mode) || (properties.st_mode & 0077) != 0 || properties.st_uid != geteuid())
    {
        errno = S_ISDIR(properties.st_mode) ? EACCES : ENOTDIR;
        return -1;
    }
    char path[256];
    if (snprintf(path, sizeof(path), "%s/owner.lock", directory) >= (int)sizeof(path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0)
        return fd;
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}
