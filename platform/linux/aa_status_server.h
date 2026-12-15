#ifndef AA_STATUS_SERVER_H
#define AA_STATUS_SERVER_H

#include "rtaa/receiver.h"
#include <sys/stat.h>
#include <sys/un.h>

typedef struct
{
    int fd;
    struct sockaddr_un address;
    struct stat bound;
} aa_status_server;

int aa_status_open(aa_status_server *server, const char *path);
void aa_status_step(const aa_status_server *server, const rtaa_receiver *receiver);
void aa_status_close(aa_status_server *server);
#endif
